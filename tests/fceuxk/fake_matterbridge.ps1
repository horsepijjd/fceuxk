<#
.SYNOPSIS
A small fake of Matterbridge's API gateway for the FCEUXK chat tests (Windows; the Linux tests
use fake_matterbridge.py, which behaves the same).

.DESCRIPTION
Serves on 127.0.0.1:<Port> until POST /test/stop:
  GET  /api/messages   the messages buffered since the previous GET as a JSON array, then the
                       buffer is cleared (Matterbridge's API buffer works this way)
  POST /api/message    accepts {"username","text","gateway"} as Matterbridge does and records it
  Both need "Authorization: Bearer <Token>" when -Token is set (401 otherwise).
Test control (no token needed):
  POST /test/inject    adds a message object (JSON) to the buffer, as if another bridge sent it
  GET  /test/received  the messages posted to /api/message so far, with "authorized" flags
  GET  /test/stats     {"gets":n,"posts":n,"unauthorized":n}
Messages posted to /api/message are also put into the buffer with "protocol":"api" and
"account":"api.fceuxk", the way a second API client on the same gateway would see them, so the
client must filter its own lines.
Runs in Windows PowerShell 5.1 and PowerShell 7.
#>
param(
	[int]$Port = 4242,
	[string]$Token = '',
	[string]$Gateway = 'fkgateway'
)
$ErrorActionPreference = 'Stop'
Add-Type @'
using System;
using System.Collections.Generic;
using System.IO;
using System.Net;
using System.Net.Sockets;
using System.Text;
using System.Threading;
public class FkFakeMatterbridge {
	readonly TcpListener listener;
	readonly string token, gateway;
	readonly object sync = new object();
	readonly List<string> buffer = new List<string>();
	readonly List<string> received = new List<string>();
	int gets, posts, unauthorized, nextId = 1;
	public volatile bool Stopped;
	public FkFakeMatterbridge(int port, string token, string gateway) {
		this.token = token; this.gateway = gateway;
		listener = new TcpListener(IPAddress.Loopback, port);
		listener.Start();
	}
	static string Json(string s) {
		StringBuilder b = new StringBuilder("\"");
		foreach (char c in s) {
			if (c == '"' || c == '\\') b.Append('\\').Append(c);
			else if (c < 0x20) b.AppendFormat("\\u{0:x4}", (int)c);
			else b.Append(c);
		}
		return b.Append('"').ToString();
	}
	// Minimal reader for the flat string fields of a JSON object.
	static Dictionary<string, string> Fields(string body) {
		Dictionary<string, string> d = new Dictionary<string, string>();
		int i = 0;
		Func<string> str = null;
		str = delegate {
			StringBuilder b = new StringBuilder();
			i++;
			while (i < body.Length && body[i] != '"') {
				if (body[i] == '\\' && i + 1 < body.Length) {
					i++;
					char e = body[i];
					if (e == 'u' && i + 4 < body.Length) { b.Append((char)Convert.ToInt32(body.Substring(i + 1, 4), 16)); i += 4; }
					else b.Append(e == 'n' ? '\n' : e == 't' ? '\t' : e == 'r' ? '\r' : e);
				} else b.Append(body[i]);
				i++;
			}
			i++;
			return b.ToString();
		};
		while (i < body.Length) {
			if (body[i] == '"') {
				string key = str();
				while (i < body.Length && (body[i] == ' ' || body[i] == ':')) i++;
				if (i < body.Length && body[i] == '"') d[key] = str();
			} else i++;
		}
		return d;
	}
	string Message(Dictionary<string, string> f) {
		string[] keys = { "text", "channel", "username", "userid", "avatar", "account", "event", "protocol", "gateway", "parent_id", "id" };
		StringBuilder b = new StringBuilder("{");
		bool first = true;
		foreach (string k in keys) {
			string v;
			if (!f.TryGetValue(k, out v)) v = k == "gateway" ? gateway : k == "id" ? (nextId++).ToString() : "";
			if (!first) b.Append(',');
			b.Append(Json(k)).Append(':').Append(Json(v));
			first = false;
		}
		b.Append(",\"timestamp\":\"2026-01-01T00:00:00Z\",\"Extra\":null}");
		return b.ToString();
	}
	public void Run() {
		while (!Stopped) {
			if (!listener.Pending()) { Thread.Sleep(10); continue; }
			TcpClient c = listener.AcceptTcpClient();
			try { Serve(c); } catch (Exception) { }
			c.Close();
		}
		listener.Stop();
	}
	void Serve(TcpClient c) {
		c.ReceiveTimeout = 3000;
		NetworkStream s = c.GetStream();
		List<byte> head = new List<byte>();
		while (true) {
			int b = s.ReadByte();
			if (b < 0) return;
			head.Add((byte)b);
			int n = head.Count;
			if (n >= 4 && head[n - 4] == 13 && head[n - 3] == 10 && head[n - 2] == 13 && head[n - 1] == 10) break;
			if (n > 65536) return;
		}
		string[] lines = Encoding.ASCII.GetString(head.ToArray()).Split(new[] { "\r\n" }, StringSplitOptions.None);
		string[] req = lines[0].Split(' ');
		string method = req[0], path = req.Length > 1 ? req[1] : "/";
		int length = 0; string auth = null;
		foreach (string l in lines) {
			int colon = l.IndexOf(':');
			if (colon < 0) continue;
			string name = l.Substring(0, colon).Trim().ToLowerInvariant(), value = l.Substring(colon + 1).Trim();
			if (name == "content-length") length = int.Parse(value);
			if (name == "authorization") auth = value;
		}
		byte[] bodyBytes = new byte[length];
		int got = 0;
		while (got < length) { int r = s.Read(bodyBytes, got, length - got); if (r <= 0) break; got += r; }
		string body = Encoding.UTF8.GetString(bodyBytes, 0, got);
		bool authorized = string.IsNullOrEmpty(token) || auth == "Bearer " + token;
		int status = 200; string reply = "";
		lock (sync) {
			if (path == "/api/messages" && method == "GET") {
				if (!authorized) { status = 401; unauthorized++; reply = "{\"message\":\"Unauthorized\"}"; }
				else { gets++; reply = "[" + string.Join(",", buffer.ToArray()) + "]"; buffer.Clear(); }
			} else if (path == "/api/message" && method == "POST") {
				if (!authorized) { status = 401; unauthorized++; reply = "{\"message\":\"Unauthorized\"}"; }
				else {
					posts++;
					Dictionary<string, string> f = Fields(body);
					received.Add("{\"authorized\":true,\"username\":" + Json(f.ContainsKey("username") ? f["username"] : "") +
						",\"text\":" + Json(f.ContainsKey("text") ? f["text"] : "") + ",\"gateway\":" + Json(f.ContainsKey("gateway") ? f["gateway"] : "") + "}");
					f["protocol"] = "api"; f["account"] = "api.fceuxk";
					reply = Message(f);
					buffer.Add(reply);
				}
			} else if (path == "/test/inject" && method == "POST") {
				buffer.Add(Message(Fields(body)));
				reply = "{}";
			} else if (path == "/test/received") {
				reply = "[" + string.Join(",", received.ToArray()) + "]";
			} else if (path == "/test/stats") {
				reply = "{\"gets\":" + gets + ",\"posts\":" + posts + ",\"unauthorized\":" + unauthorized + "}";
			} else if (path == "/test/stop") {
				Stopped = true; reply = "{}";
			} else { status = 404; reply = "{}"; }
		}
		byte[] data = Encoding.UTF8.GetBytes(reply);
		string header = "HTTP/1.1 " + status + (status == 200 ? " OK" : status == 401 ? " Unauthorized" : " Not Found") +
			"\r\nContent-Type: application/json; charset=UTF-8\r\nContent-Length: " + data.Length + "\r\nConnection: close\r\n\r\n";
		byte[] h = Encoding.ASCII.GetBytes(header);
		s.Write(h, 0, h.Length); s.Write(data, 0, data.Length); s.Flush();
	}
}
'@
$server = New-Object FkFakeMatterbridge($Port, $Token, $Gateway)
Write-Host "fake Matterbridge on 127.0.0.1:$Port"
$server.Run()

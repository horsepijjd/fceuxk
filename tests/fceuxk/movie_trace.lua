-- FCEUX Lua script for the FCEUXK movie tests (works in stock FCEUX 2.8.1, which has no
-- FCEUXK_MOVIE_TRACE hook): while a movie plays, logs "F <record> <fnv1a RAM>" after every movie
-- frame and "END <records>" once it finished, to the file named in FCEUXK_LUA_TRACE (default
-- movie-trace.txt in the working folder). The FNV-1a hash of $0000-$07FF is the one of the
-- netplay test log and of FCEUXK's movie trace (third column).

local path = os.getenv("FCEUXK_LUA_TRACE") or "movie-trace.txt"
local out = assert(io.open(path, "w"))
local ended = false

local function fnv(s)
	local h = 2166136261
	for i = 1, #s do
		h = bit.bxor(h, string.byte(s, i)) % 4294967296
		-- h * 16777619 mod 2^32, with 16777619 = 2^24 + 403 (exact in doubles)
		h = (bit.lshift(h, 24) % 4294967296 + h * 403) % 4294967296
	end
	return h
end

-- The movie frame counter counts records read (it is already advanced when "before emulation"
-- callbacks run): a frame that advanced it while playing ran movie record counter - 1.
local last = 0
local wasPlaying = false
emu.registerafter(function()
	if ended then
		return
	end
	local playing = movie.mode() == "playback"
	local count = movie.framecount()
	if playing and count == last + 1 then
		out:write(string.format("F %d %08x\n", last, fnv(memory.readbyterange(0, 0x800))))
	elseif wasPlaying and not playing then
		out:write(string.format("END %d\n", last))
		ended = true
	end
	last = count
	wasPlaying = playing
	out:flush()
end)

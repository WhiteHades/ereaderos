-- SPDX-License-Identifier: MIT
-- Replaces each Lua file named on stdin with LuaJIT bytecode of itself, debug
-- information kept, so KOReader starts without parsing its sources. Run from
-- the KOReader directory with relative paths: chunk names stay as in source.
for path in io.lines() do
    local chunk = assert(loadfile(path))
    local out = assert(io.open(path, "wb"))
    out:write(string.dump(chunk))
    out:close()
end

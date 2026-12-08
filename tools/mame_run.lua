-- atma run harness for MAME's tbblue driver.
--
-- MAME loads a .nex three ways and only one works for us:
--   -snapshot file.nex   loads before the boot ROM runs; the driver leaves the boot ROM
--                        mapped over MMU slots 0-1 (m_bootrom_en never clears because
--                        nothing writes NextReg 0x03), so every engine slot1_map() window
--                        write lands on ROM and the tilemap backend sees nothing.
--   SD card image        wants TBBLUE.FU + config on the card; heavier than a test needs.
--   image device load    what this script does: let the boot ROM run far enough to write
--                        NextReg 0x03 (which releases the ROM banks), then push the .nex
--                        through the snapshot image device and zero the RAM the .nex did
--                        not bring (MAME fills RAM with random bytes at machine start;
--                        real hardware powers up zeroed, so uninitialised banks render
--                        as snow here and black there).
--
-- The .nex path comes from the environment (MAME's Lua has no CLI args):
--   ATMA_NEX=build/zxn/tilemap/tilemap.nex mame tbblue -window -sound none \
--     -autoboot_script tools/mame_run.lua
--
-- The wipe skips exactly the 8K pages the .nex file fills. The header (as
-- written by z88dk appmake, struct nex_hdr in src/appmake/zx-util.c) keeps
-- one presence byte per 16K bank in Banks[112] at offset 0x12, and 16K bank
-- N occupies 8K pages 2N and 2N+1. A single-bank program (Banks[2] set)
-- skips pages 4/5, which is what earlier versions of this script hardcoded.
-- A larger program spans more banks: demo/world ships banks 0 and 2 (pages
-- 0/1 hold its 0xC000+ content), and wiping those zeroed real code.

local nex = os.getenv("ATMA_NEX")
if not nex then
    print("mame_run: ATMA_NEX not set (path to a .nex file)")
    return
end

-- skip[p] is true when 8K page p holds file-backed data from the .nex.
local skip = {}
do
    local f = assert(io.open(nex, "rb"))
    local hdr = f:read(512)
    f:close()
    assert(hdr and #hdr == 512, "mame_run: cannot read a 512 byte .nex header")
    for i = 0, 111 do
        if string.byte(hdr, 0x13 + i) ~= 0 then  -- Banks[i], header offset 0x12
            skip[i * 2] = true
            skip[i * 2 + 1] = true
        end
    end
end

local frames = 0
local loaded = false

emu.register_frame_done(function()
    frames = frames + 1
    if frames == 100 and not loaded then
        local iow = manager.machine.devices[":maincpu"].spaces["io"]
        local mem = manager.machine.devices[":maincpu"].spaces["program"]

        -- Boot ROM writes NextReg 0x03 during init; that write is what unmaps it.
        iow:write_u8(0x243B, 0x03)
        iow:write_u8(0x253B, 0x00)

        local ok, err = pcall(function()
            manager.machine.images[":snapshot"]:load(nex)
        end)
        if not ok then
            print("mame_run: nex load failed: " .. tostring(err))
            return
        end

        for p = 0, 223 do
            if not skip[p] then
                iow:write_u8(0x243B, 0x56)  -- MMU slot 6, 0xC000-0xDFFF
                iow:write_u8(0x253B, p)
                for i = 0, 8191 do mem:write_u8(0xC000 + i, 0) end
            end
        end
        loaded = true
    end
end)

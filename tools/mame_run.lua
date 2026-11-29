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
-- Banks 4 and 5 (8K pages 4, 5) are skipped by the wipe: the z88dk .nex ships exactly one
-- 16K bank loaded there, and that is the running program.
-- TODO: the .nex header carries a bitmap of which 16K banks it includes;
-- skip exactly those instead of assuming banks 4/5, or a game that ships
-- a data bank gets its data zeroed after load.

local nex = os.getenv("ATMA_NEX")
if not nex then
    print("mame_run: ATMA_NEX not set (path to a .nex file)")
    return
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
            if p ~= 4 and p ~= 5 then
                iow:write_u8(0x243B, 0x56)  -- MMU slot 6, 0xC000-0xDFFF
                iow:write_u8(0x253B, p)
                for i = 0, 8191 do mem:write_u8(0xC000 + i, 0) end
            end
        end
        loaded = true
    end
end)

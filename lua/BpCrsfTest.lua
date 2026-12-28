-- CRSF backpack test for EdgeTX.
--
-- Pings the TX backpack over CRSF a few times a second and shows the replies.
-- Needs the main ExpressLRS TX with the backpack CRSF connector, Backpack set to
-- On in ExpressLRS Lua, and the CRSF test backpack firmware on the backpack.
--
-- Copy to /SCRIPTS/TOOLS/ on the radio's SD card.

local BACKPACK = 0x12       -- address of the test backpack
local HANDSET = 0xEA        -- CRSF address of the radio
local DEVICE_PING = 0x28
local DEVICE_INFO = 0x29
local PING_INTERVAL = 25    -- in 10 ms ticks
local REPLY_TIMEOUT = 100   -- in 10 ms ticks

local sent = 0
local replies = 0
local backpackPings = nil
local deviceName = nil
local lastSend = 0
local lastReply = 0
local roundTrip = nil

local function readUint32(data, i)
  return ((data[i] * 256 + data[i + 1]) * 256 + data[i + 2]) * 256 + data[i + 3]
end

local function parseDeviceInfo(data)
  -- data[1] = destination, data[2] = origin, then name, serial number, ...
  local i = 3
  local name = ""
  while data[i] ~= nil and data[i] ~= 0 do
    name = name .. string.char(data[i])
    i = i + 1
  end
  deviceName = name
  if data[i + 4] ~= nil then
    backpackPings = readUint32(data, i + 1) -- the test backpack puts its ping count here
  end
end

local function pollReplies()
  while true do
    local command, data = crossfireTelemetryPop()
    if command == nil then
      return
    end
    if command == DEVICE_INFO and data[2] == BACKPACK then
      replies = replies + 1
      lastReply = getTime()
      roundTrip = (lastReply - lastSend) * 10
      parseDeviceInfo(data)
    end
  end
end

local function draw(now)
  local small = LCD_W < 212
  local flags = small and SMLSIZE or 0
  local lineHeight = small and 8 or 22
  local y = 0
  local function line(text)
    lcd.drawText(2, y, text, flags)
    y = y + lineHeight
  end

  lcd.clear()
  line("CRSF backpack test")
  if replies > 0 and now - lastReply < REPLY_TIMEOUT then
    line("Status: OK")
  else
    line("Status: no reply (Backpack On?)")
  end
  line("Sent " .. sent .. "  Replies " .. replies)
  line("Backpack got: " .. (backpackPings and tostring(backpackPings) or "-"))
  line("Round trip: " .. (roundTrip and (roundTrip .. " ms") or "-"))
  line("Device: " .. (deviceName or "-"))
end

local function run(event)
  if event == EVT_VIRTUAL_EXIT then
    return 1
  end

  local now = getTime()
  if now - lastSend >= PING_INTERVAL then
    if crossfireTelemetryPush(DEVICE_PING, { BACKPACK, HANDSET }) then
      sent = sent + 1
      lastSend = now
    end
  end

  pollReplies()
  draw(now)
  return 0
end

return { run = run }

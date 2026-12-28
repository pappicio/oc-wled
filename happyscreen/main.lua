-- The WLED strip on the touchscreen. OC WLED signs up to Moonraker as the agent "oc_wled" and this page asks it there:
-- nothing goes through Klipper, so a print is never touched. The same file is in oc-wled and in the API Server.
local STATES = {
  idle = "Idle", heating = "Heating", ready = "Ready", printing = "Printing", paused = "Paused", complete = "Complete",
  cancelled = "Cancelled", cooldown = "Cooling down", error = "Error", klipper_wait = "Waiting for Klipper", klipper_ok = "Klipper ready",
}
local page = ui.page {title = "WLED"}
local line = page:text {text = "Looking for the strip...", colour = "dim"}
local power, level, note, keep, tile
local open, asked, sent, seen = false, nil, 0, {}
local rows, ticked, buttons = {}, {}, nil  -- the buttons ticked in the page of OC WLED, and which version of them

-- only what has changed: a value set again would move what a finger holds
local function show(widget, key, value)
  local id = tostring(widget.id) .. key
  if seen[id] ~= value then
    seen[id] = value
    widget:set(key, value)
  end
end

local function draw(s, problem)
  local text, colour = nil, "dim"
  if not s then
    text, colour = problem, "warning"
  elseif not s.chosen then
    text, colour = "No WLED chosen yet: open the OC WLED page in a browser", "warning"
  elseif not s.enabled then
    text, colour = "OC WLED is switched off in its page", "warning"
  elseif not s.strip then
    text, colour = "The strip does not answer", "warning"
  else
    local what = s.playing or ""
    text = s.testing and "Playing: " .. (what ~= "" and what or STATES[s.state] or s.state) or "Now: " .. (STATES[s.state] or tostring(s.state))
  end
  show(line, "text", text)
  show(line, "colour", colour)
  show(tile, "value", not s and "-" or not s.on and "Off" or s.strip and math.floor(s.brightness + 0.5) .. "%" or "No strip")
  if s then
    show(power, "value", s.on)
    show(level, "value", s.brightness)
    for id, button in pairs(ticked) do
      show(button, "colour", s.testing and s.id == id and "accent" or "card")
    end
  end
end

local ask

-- the rows of buttons, and under them the switch: things are added at the end, so it is made again too
local playing
local function place(items)
  for _, row in ipairs(rows) do
    row:remove()
  end
  if keep then
    keep:remove()
  end
  rows, ticked = {}, {}
  for i, item in ipairs(items) do
    if i % 3 == 1 then
      rows[#rows + 1] = page:row()
    end
    ticked[item.id] = rows[#rows]:button {
      text = item.text, colour = "card",
      on_tap = function()
        if playing == item.id then
          ask("test_stop")
        else
          ask("play", {id = item.id, keep = storage.get("keep", false)})
        end
      end,
    }
  end
  show(note, "text", #items > 0 and "Tap to play, tap again to stop" or "No buttons yet: tick HappyScreen in the page of OC WLED, in a browser")
  keep = page:switch {
    text = "Keep it on", detail = "Until you stop it or a print starts, not only for 10 seconds", value = storage.get("keep", false),
    on_change = function(_, on) storage.set("keep", on) end,
  }
end

function ask(method, arguments)
  if method == "state" and asked and os.time() - asked < 10 then
    return  -- still waiting for the answer before
  end
  if method ~= "state" then
    sent = sent + 1
  end
  local mine = sent
  asked = os.time()
  printer.call("server.extensions.request", {agent = "oc_wled", method = method, arguments = arguments or {}}, function(state, error)
    asked = nil
    if mine == sent then  -- not an answer from before the last tap
      state = type(state) == "table" and state or nil
      playing = state and state.testing and state.id or nil
      if state and state.items then
        buttons = state.buttons
        place(state.items)
      end
      draw(state, error and "OC WLED is not answering")
      if state and state.items then
        return
      elseif state and state.buttons and state.buttons ~= buttons then
        ask("buttons")
      end
    end
  end)
end

power = page:switch {
  text = "Strip", value = false,
  on_change = function(self, on)
    seen[tostring(self.id) .. "value"] = on
    ask("power", {on = on})
  end,
}
level = page:slider {
  text = "Brightness", min = 1, max = 100, value = 50, format = "%.0f%%",
  on_change = function(self, value)
    seen[tostring(self.id) .. "value"] = value
    ask("brightness", {value = value})
  end,
}
note = page:text {text = "", colour = "dim"}

tile = ui.tile {id = "wled", title = "WLED", icon = "light", colour = "accent", page = page, value = "-"}

page:set {
  on_open = function() open = true; ask("state", {opened = true}) end,
  on_close = function() open = false end,
}
local turn = 0
every(2, function()
  turn = turn + 1
  if open or turn % 15 == 0 then
    ask("state")
  end
end)
ask("state")

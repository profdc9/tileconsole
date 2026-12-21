-- oneway.lua: a small platformer with tiles that can be gone through one way only. Planks to jump up through and stand on, grates to
-- drop down through but not jump back up, and gates to walk through to the right only, or to the left only. Find the five gems.
--
-- The tile library knows solid tiles, one-way tiles (solid from above only) and trigger tiles, which stop nothing: actormove only says
-- that the actor touched one. Here every one-way tile is a trigger, and the program's own flags say which way it may not be entered:
--
--   4 (trigger) + 8    not going right   a gate to go through to the left only   ("<" in the level below)
--               + 16   not going left    a gate to go through to the right only  (">")
--               + 32   not going down    a plank: jump up through it, stand on it ("=")
--               + 64   not going up      a grate: drop down through it, but not back up ("v")
--
-- After each move (across, then up or down) that actormove says touched a trigger, the program looks at the tiles the front of the
-- player has just come into. If one of them may not be entered that way, it puts the player back up against it, as a solid tile would
-- have stopped it. A tile stops the player only at the side it is entered by, so one half way through a gate can still go back.
--
--   the arrows (the D-pad)               move
--   Z (the pad's right face button)      jumps: hold it for a higher jump
--   down and Z                           drops down through a plank
--   Enter (Start)                        plays again after the end
--   Escape (Select)                      leaves
--
-- Everything the game knows is in the global `game`, so it can be looked at from the prompt when the program has ended.

-- ---- the level ----

-- # stone   = plank   v grate   > gate to the right only   < gate to the left only   * a gem   P where the player starts
-- (The top row is under the line that shows the gems and the time.)
local LEVEL = {
  "####################",
  "#.........#........#",
  "#.........#........#",
  "#.........#........#",
  "#*........>......*.#",
  "#=========####vv####",
  "#.........#........#",
  "#.........#........#",
  "#=========#........#",
  "#....#...##......*.#",
  "#....#.*.##vv#######",
  "#====######........#",
  "#.........#........#",
  "#.P.......<......*.#",
  "####################",
}

-- ---- the numbers ----

local TILE = 16
local F_SOLID, F_TRIGGER = 1, 4                          -- the tile library's flags
local NO_RIGHT, NO_LEFT, NO_DOWN, NO_UP = 8, 16, 32, 64  -- the program's: which way a trigger tile may not be entered
local HIT_TOUCH = 16                                     -- actormove's bit for "touched a trigger tile" (not a tile flag)

-- Speeds in pixels a frame, as platform.lua's (the C platformer's, in 256ths of a pixel).
local WALK_MAX = 0x180 / 256
local ACCEL, AIR_ACCEL = 0x14 / 256, 0x0E / 256
local FRICTION, AIR_FRICTION, SKID = 0x12 / 256, 0x04 / 256, 0x28 / 256
local GRAVITY, MAX_FALL = 0x38 / 256, 0x500 / 256        -- (moves stay under a tile a frame, so a move comes into one new tile at most)
local JUMP_SPEED, JUMP_CUT = 0x500 / 256, 0x180 / 256    -- about 3.5 tiles high with the button held
local COYOTE_FRAMES, JUMP_BUFFER_FRAMES = 6, 6
local JUMP = "b"                                         -- the pad's right face button, Z on the keyboard

local EV_JUMP, EV_GEM, EV_BONK, EV_DROP, EV_WIN = 1, 2, 4, 8, 16   -- what happened in a frame, for the sounds

local T_STONE, T_PLANK, T_GRATE, T_GATE_RIGHT, T_GATE_LEFT = 1, 2, 3, 4, 5
local T_FREE = 6                                         -- the yellow letters from here
local S_IDLE, S_RUN1, S_RUN2, S_JUMP = 1, 2, 3, 4        -- the player
local S_GEM = 5                                          -- 5 to 8: a gem sparkling
local A_GEM = 1                                          -- animation table 1: the sparkle

gfx(16)

-- ---- colours ----

-- Each picture is drawn with small numbers, and each kind turns them into characters of its own: number n is the n-th character of
-- the string, and that character's palette entry is the colour (as in platform.lua).
local STONE_CH, PLANK_CH, ARROW_CH, PLAYER_CH, GEM_CH = "abc", "def", "gh", "nopqrs", "GHIJ"

local function colours(chars, list)
  for i = 1, #list do
    palette(chars:sub(i, i), list[i][1], list[i][2], list[i][3])
  end
end

palette(0, 24, 26, 44)                                                     -- the backdrop: a dark cave
colours(STONE_CH, {{120, 118, 140}, {88, 86, 108}, {56, 54, 74}})          -- stone: light, middle, dark
colours(PLANK_CH, {{196, 146, 84}, {156, 104, 54}, {102, 64, 32}})         -- wood
colours(ARROW_CH, {{34, 70, 52}, {110, 230, 120}})                         -- a one-way tile's stripes, and its arrows
colours(PLAYER_CH, {{40, 20, 60}, {240, 140, 40}, {200, 90, 30}, {255, 255, 255}, {20, 20, 40}, {80, 50, 140}})
colours(GEM_CH, {{40, 200, 230}, {190, 250, 255}, {20, 110, 160}, {255, 255, 255}})
palette("Y", 255, 230, 80)                                                 -- ALL GEMS!

-- ---- drawing a 16 x 16 picture ----

local px = {}   -- px[y * 16 + x + 1]: the colour number of the pixel x, y (0 is see-through)

local function clear(c)
  for i = 1, 256 do px[i] = c or 0 end
end

local function get(x, y) return px[y * 16 + x + 1] end

local function put(x, y, c)
  if x >= 0 and x < 16 and y >= 0 and y < 16 then px[y * 16 + x + 1] = c end
end

local function rect(x, y, w, h, c)
  for j = 0, h - 1 do
    for i = 0, w - 1 do put(x + i, y + j, c) end
  end
end

local function ellipse(cx, cy, rx, ry, c)
  for y = 0, 15 do
    for x = 0, 15 do
      local dx, dy = x - cx, y - cy
      if dx * dx * ry * ry + dy * dy * rx * rx <= rx * rx * ry * ry then put(x, y, c) end
    end
  end
end

local function mirror()                                  -- left for right
  for y = 0, 15 do
    for x = 0, 7 do
      local i, j = y * 16 + x + 1, y * 16 + 15 - x + 1
      px[i], px[j] = px[j], px[i]
    end
  end
end

local function turn()                                    -- a quarter turn clockwise: what pointed right points down
  local old = {table.unpack(px)}
  for y = 0, 15 do
    for x = 0, 15 do px[y * 16 + x + 1] = old[(15 - x) * 16 + y + 1] end
  end
end

local function pack(chars)                               -- the picture as a string for tiledef or sprdef
  local s = {}
  for i = 1, 256 do
    local c = px[i]
    s[i] = c == 0 and "." or chars:sub(c, c)
  end
  return table.concat(s)
end

-- ---- the tiles ----

clear(2)                                                 -- stone: a block with light top and left edges, and a few specks
for i = 0, 15 do
  put(i, 0, 1)
  put(0, i, 1)
  put(i, 15, 3)
  put(15, i, 3)
end
for i = 0, 11 do put(2 + (i * 7) % 12, 2 + (i * 5) % 12, i % 2 == 0 and 3 or 1) end
tiledef(T_STONE, pack(STONE_CH))
settileflags(T_STONE, F_SOLID)

clear()                                                  -- a plank: wood along the top, where it stops what comes down onto it
rect(0, 0, 16, 1, 1)
rect(0, 1, 16, 3, 2)
rect(0, 4, 16, 1, 3)
put(2, 2, 3)
put(13, 2, 3)
tiledef(T_PLANK, pack(PLANK_CH))
settileflags(T_PLANK, F_TRIGGER | NO_DOWN)

clear()                                                  -- a gate to the right only: faint stripes, and two arrows the way it goes
for x = 1, 15, 4 do rect(x, 0, 1, 16, 1) end
for _, tip in ipairs({7, 13}) do
  for k = 0, 3 do
    rect(tip - k - 1, 7 - k, 2, 1, 2)
    rect(tip - k - 1, 8 + k, 2, 1, 2)
  end
end
tiledef(T_GATE_RIGHT, pack(ARROW_CH))
settileflags(T_GATE_RIGHT, F_TRIGGER | NO_LEFT)
mirror()                                                 -- the gate to the left only
tiledef(T_GATE_LEFT, pack(ARROW_CH))
settileflags(T_GATE_LEFT, F_TRIGGER | NO_RIGHT)
mirror()
turn()                                                   -- the grate: the same, pointing down
tiledef(T_GRATE, pack(ARROW_CH))
settileflags(T_GRATE, F_TRIGGER | NO_UP)

-- ---- the sprites ----

for frame = S_IDLE, S_JUMP do                            -- the player: platform.lua's ball with an eye and two feet
  clear()
  ellipse(8, 8, 7, 7, 1)
  ellipse(8, 8, 6, 6, 2)
  for y = 0, 15 do
    for x = 0, 15 do
      if get(x, y) == 2 and (x - 8) + (y - 8) > 4 then put(x, y, 3) end
    end
  end
  rect(9, 5, 3, 4, 4)
  rect(11, 6, 1, 2, 5)
  if frame == S_IDLE then
    rect(4, 13, 3, 2, 6); rect(9, 13, 3, 2, 6)
  elseif frame == S_RUN1 then
    rect(2, 13, 3, 2, 6); rect(10, 12, 3, 2, 6)
  elseif frame == S_RUN2 then
    rect(5, 13, 3, 2, 6); rect(7, 13, 3, 2, 6)
  else
    rect(4, 12, 3, 2, 6); rect(9, 12, 3, 2, 6)
  end
  sprdef(frame, pack(PLAYER_CH))
end

local SPARKLE = {{5, 5}, false, {10, 7}, false}          -- where a glint is in each frame
for f = 1, 4 do                                          -- a gem: a diamond, lighter at the top left, with a glint now and then
  clear()
  for y = 0, 15 do
    for x = 0, 15 do
      local d = math.abs(x - 8) + math.abs(y - 8)
      if d <= 6 then put(x, y, d == 6 and 3 or (x + y < 15 and 2 or 1)) end
    end
  end
  if SPARKLE[f] then
    local x, y = SPARKLE[f][1], SPARKLE[f][2]
    put(x, y, 4); put(x - 1, y, 4); put(x + 1, y, 4); put(x, y - 1, 4); put(x, y + 1, 4)
  end
  sprdef(S_GEM + f - 1, pack(GEM_CH))
end
animdef(A_GEM, "loop", 10, {S_GEM, S_GEM + 1, S_GEM + 2, S_GEM + 3})

-- ---- the maps: layer 1 the level, layer 2 the line at the top ----

newmap(20, 15, 1)                                        -- layer 1 is the solid layer at first, and the map functions work on it
local starts, gem_at = nil, {}                           -- where the player starts, and where the gems are (in tiles)
local KIND = {["#"] = T_STONE, ["="] = T_PLANK, ["v"] = T_GRATE, [">"] = T_GATE_RIGHT, ["<"] = T_GATE_LEFT}
for y, row in ipairs(LEVEL) do
  for x = 1, #row do
    local c = row:sub(x, x)
    if KIND[c] then tile(x - 1, y - 1, KIND[c]) end
    if c == "*" then gem_at[#gem_at + 1] = {x = x - 1, y = y - 1} end
    if c == "P" then starts = {x = x - 1, y = y - 1} end
  end
end

newmap(20, 15, 2)
font("GEMSTIALPR!/.0123456789")                          -- white letters, in tiles from 255 down
local yellow, free = {}, T_FREE                          -- yellow[c]: the tile of a yellow c, a copy of the white one
for c in ("ALGEMS!"):gmatch(".") do
  yellow[c] = free
  tiledef(free, (tiledef((chartile(c))):gsub("\252", "Y")))   -- 252 is the font's white
  free = free + 1
end

-- ---- the actors ----

local function body(sprite, ox, oy, w, h)                -- an actor that moves, with its speed and its collision box
  local b = {a = actor(sprite, 0, 0), vx = 0, vy = 0, ox = ox, oy = oy, w = w, h = h, on_ground = false}
  actorbox(b.a, ox, oy, w, h)
  actorlayer(b.a, 1)                                     -- in front of the level, behind the line at the top
  return b
end

game = {p = body(S_IDLE, 3, 2, 10, 14), gems = {}}
local g = game
for i, at in ipairs(gem_at) do
  local a = actor(S_GEM, at.x * TILE, at.y * TILE)
  actorbox(a, 3, 3, 10, 10)
  actorlayer(a, 1)
  actoranim(a, A_GEM)
  g.gems[i] = {a = a, taken = false}
end

-- ---- moving through the tiles ----

local function left(b) return actorx(b.a) // 1 + b.ox end   -- the box's left and top, in whole pixels
local function top(b) return actory(b.a) // 1 + b.oy end

-- Sideways by vx. actormove stops at solid tiles; then, if it touched a trigger tile, and the box's front edge has come into a new column
-- of tiles, and a tile of that column (where the box is) may not be entered going this way, the box goes back up against that column.
-- Returns true if something stopped it, and the speed it had then.
local function move_x(b)
  if b.vx == 0 then return false end
  local a, speed = b.a, b.vx
  local before = left(b)
  local hit = actormove(a, b.vx, 0)
  local x, y = actorpos(a)
  if hit & 3 ~= 0 then                                   -- a solid tile: right up against it, a whole pixel
    actorpos(a, x // 1, y)
    b.vx = 0
    return true, 0
  end
  if hit & HIT_TOUCH ~= 0 then
    local l, t = x // 1 + b.ox, y // 1 + b.oy
    if b.vx > 0 then
      local col = (l + b.w - 1) // TILE                  -- the column the right edge is in now
      if col > (before + b.w - 1) // TILE and tilebox(col * TILE, t, 1, b.h) & NO_RIGHT ~= 0 then
        actorpos(a, col * TILE - b.w - b.ox, y)
        b.vx = 0
        return true, speed
      end
    else
      local col = l // TILE                              -- the column the left edge is in now
      if col < before // TILE and tilebox(col * TILE + TILE - 1, t, 1, b.h) & NO_LEFT ~= 0 then
        actorpos(a, (col + 1) * TILE - b.ox, y)
        b.vx = 0
        return true, speed
      end
    end
  end
  return false
end

-- Up or down by vy, the same way, a row of tiles at a time. Landing (on a solid tile or on one that may not be entered going down)
-- puts it on the ground. Returns true if a tile that may not be entered going up stopped it.
local function move_y(b)
  if b.vy == 0 then return false end
  local a = b.a
  local before = top(b)
  local hit = actormove(a, 0, b.vy)
  local x, y = actorpos(a)
  if hit & 12 ~= 0 then                                  -- a solid tile, under or over it
    actorpos(a, x, y // 1)
    if hit & 8 ~= 0 then b.on_ground = true end
    b.vy = 0
    return false
  end
  if hit & HIT_TOUCH ~= 0 then
    local l, t = x // 1 + b.ox, y // 1 + b.oy
    if b.vy > 0 then
      local row = (t + b.h - 1) // TILE                  -- the row the bottom edge is in now
      if row > (before + b.h - 1) // TILE and tilebox(l, row * TILE, b.w, 1) & NO_DOWN ~= 0 then
        actorpos(a, x, row * TILE - b.h - b.oy)          -- landed on it
        b.on_ground = true
        b.vy = 0
        return false
      end
    else
      local row = t // TILE                              -- the row the top edge is in now
      if row < before // TILE and tilebox(l, row * TILE + TILE - 1, b.w, 1) & NO_UP ~= 0 then
        actorpos(a, x, (row + 1) * TILE - b.oy)          -- bumped its underside
        b.vy = 0
        return true
      end
    end
  end
  b.on_ground = false
  return false
end

-- Is there something to stand on right under the feet: a solid tile, or the top of one that may not be entered going down?
local function standing(b)
  if b.vy < 0 then return false end
  local bottom = top(b) + b.h                            -- the row of pixels under the feet
  local f = tilebox(left(b), bottom, b.w, 1)
  return f & F_SOLID ~= 0 or (f & NO_DOWN ~= 0 and bottom % TILE == 0)
end

local function approach(v, target, step)
  if v < target then return math.min(v + step, target) end
  return math.max(v - step, target)
end

local function sign(v) return v > 0 and 1 or v < 0 and -1 or 0 end

-- ---- the rules ----

local function game_init()
  local p = g.p
  p.vx, p.vy, p.on_ground = 0, 0, false
  p.facing_left, p.coyote, p.jump_buffer, p.anim = false, 0, 0, 0
  actorpos(p.a, starts.x * TILE, starts.y * TILE)
  for _, gem in ipairs(g.gems) do gem.taken = false end
  g.got, g.frame, g.events, g.state = 0, 0, 0, "playing"  -- gems taken, frames played, what happened (EV_ bits), "playing" or "done"
end

local pad = {}                                           -- the buttons, read once a frame

local function read_pad()
  pad.left, pad.right, pad.down = btn(0, "left"), btn(0, "right"), btn(0, "down")
  pad.jump, pad.jump_pressed, pad.start_pressed = btn(0, JUMP), pressed(0, JUMP), pressed(0, "start")
end

local function update_player()
  local p = g.p
  p.on_ground = standing(p)
  if pad.jump_pressed then
    p.jump_buffer = JUMP_BUFFER_FRAMES
  elseif p.jump_buffer > 0 then
    p.jump_buffer = p.jump_buffer - 1
  end
  if p.on_ground then
    p.coyote = COYOTE_FRAMES
  elseif p.coyote > 0 then
    p.coyote = p.coyote - 1
  end

  -- Down and jump, standing on a plank and nothing solid, drops through it: a pixel down into it, as a plank stops only what comes into
  -- it from above.
  if p.on_ground and pad.down and pad.jump_pressed and tilebox(left(p), top(p) + p.h, p.w, 1) & F_SOLID == 0 then
    actorpos(p.a, actorx(p.a), actory(p.a) + 1)
    p.on_ground, p.coyote, p.jump_buffer = false, 0, 0
    g.events = g.events | EV_DROP
  end

  local dir = (pad.right and 1 or 0) - (pad.left and 1 or 0)
  if dir == 0 then
    p.vx = approach(p.vx, 0, p.on_ground and FRICTION or AIR_FRICTION)
  else
    local step = p.on_ground and ACCEL or AIR_ACCEL
    if sign(p.vx) == -dir then step = p.on_ground and SKID or AIR_ACCEL * 2 end
    p.vx = approach(p.vx, dir * WALK_MAX, step)
    p.facing_left = dir < 0
  end
  if p.on_ground then
    p.anim = p.vx ~= 0 and (p.anim + 1) % 256 or 0
  end

  if p.jump_buffer > 0 and (p.on_ground or p.coyote > 0) then
    p.vy = -JUMP_SPEED
    p.on_ground = false
    p.jump_buffer, p.coyote = 0, 0
    g.events = g.events | EV_JUMP
  end
  if not pad.jump and p.vy < -JUMP_CUT then p.vy = -JUMP_CUT end
  if p.on_ground then
    p.vy = 0
  else
    p.vy = math.min(p.vy + GRAVITY, MAX_FALL)
  end

  local stopped, speed = move_x(p)
  if stopped and math.abs(speed) > 0.5 then g.events = g.events | EV_BONK end   -- (a gate walked into, not one leant on)
  if move_y(p) then g.events = g.events | EV_BONK end
end

local function collect()
  for _, gem in ipairs(g.gems) do
    if not gem.taken and actorhit(g.p.a, gem.a) then
      gem.taken = true
      g.got = g.got + 1
      g.events = g.events | EV_GEM
      if g.got == #g.gems then
        g.state = "done"
        g.events = g.events | EV_WIN
      end
    end
  end
end

local function game_update()
  g.events = 0
  if g.state == "playing" then
    g.frame = g.frame + 1
    update_player()
    collect()
  elseif pad.start_pressed then
    game_init()
  end
end

-- ---- the picture ----

local shown = {}                                         -- what the line at the top shows, so that it is written only when it changes

local function draw_hud()
  local tenths = g.frame // 6
  if shown.got == g.got and shown.tenths == tenths and shown.state == g.state then return end
  shown.got, shown.tenths, shown.state = g.got, tenths, g.state
  local was = layer(2)
  tilefill(0, 0, 20, 15, 0)
  text(0, 0, string.format("GEMS %d/%d", g.got, #g.gems))
  text(10, 0, string.format("TIME %3d.%d", tenths // 10, tenths % 10))
  if g.state == "done" then
    local s = "ALL GEMS!"
    for i = 1, #s do
      local t = yellow[s:sub(i, i)]
      if t then tile(4 + i, 6, t) end
    end
    text(4, 7, "PRESS START")
  end
  layer(was)
end

local function draw()
  local p = g.p
  local frame = S_IDLE
  if not p.on_ground then
    frame = S_JUMP
  elseif p.anim > 0 then
    frame = (p.anim // 5) % 2 == 1 and S_RUN2 or S_RUN1
  end
  actortile(p.a, frame)
  actorflip(p.a, p.facing_left and 1 or 0)
  for _, gem in ipairs(g.gems) do actorhide(gem.a, gem.taken) end
  draw_hud()
end

-- ---- the sound ----

local V_JUMP, V_GEM, V_BONK, V_DROP, V_JINGLE = 1, 2, 3, 4, 5

local function blip(v, kind, n, vol, d, decay)           -- a note that ends by itself once it has decayed
  envelope(v, 0, decay, 0, 20)
  volume(v, vol)
  duty(v, d)
  tone(v, kind, n)
end

local function sweep(v, kind, from_hz, to_hz, frames, vol, d, decay)   -- one that slides from one frequency to another
  blip(v, kind, hz(from_hz), vol, d, decay)
  slide(v, hz(to_hz), frames * 1000 // 60)
end

local queued, sound_frame = {}, 0                        -- notes to play some frames from now

local function later(frames, v, kind, n, vol, d, decay)
  queued[#queued + 1] = {sound_frame + frames, v, kind, n, vol, d, decay}
end

local function sounds()
  local ev = g.events
  if ev & EV_JUMP ~= 0 then sweep(V_JUMP, "pulse", 300, 700, 8, 200, 64, 130) end
  if ev & EV_DROP ~= 0 then sweep(V_DROP, "pulse", 600, 200, 10, 160, 32, 160) end
  if ev & EV_BONK ~= 0 then blip(V_BONK, "triangle", 40, 255, 0, 120) end
  if ev & EV_GEM ~= 0 then
    later(0, V_GEM, "pulse", 88, 180, 32, 80)
    later(4, V_GEM, "pulse", 95, 180, 32, 220)
  end
  if ev & EV_WIN ~= 0 then
    for i, n in ipairs({72, 76, 79, 84}) do later((i - 1) * 7, V_JINGLE, "pulse", n, 200, 64, 200) end
    later(35, V_JINGLE, "pulse", 88, 200, 64, 700)
  end
  sound_frame = sound_frame + 1
  local kept = 0
  for i = 1, #queued do
    local q = queued[i]
    if q[1] <= sound_frame then
      blip(q[2], q[3], q[4], q[5], q[6], q[7])
    else
      kept = kept + 1
      queued[kept] = q
    end
  end
  for i = #queued, kept + 1, -1 do queued[i] = nil end
end

-- ---- the program ----

game_init()
local quit = false
while not quit do
  read_pad()
  game_update()
  draw()
  sounds()
  waitframe()
  repeat
    local k = key()
    if k == "escape" then quit = true end
  until not k
  if btn(0, "select") then quit = true end
end
silence()

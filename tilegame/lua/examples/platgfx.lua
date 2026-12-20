-- platgfx.lua: platform.lua with its pictures and its level in files instead of in the program. The rules, the sounds and the line at
-- the top are platform.lua's; what platform.lua draws and builds in code is here in two files, which the sprite, tile and map editor
-- (draw.lua) opens and changes:
--
--   platform.tgf   the palette, the tiles and their flags, the sprites and the coin's animation tables
--   platform.map   layer 1, the hills and clouds (it wraps), and layer 2, the level
--
-- Copy the three files to the card, then LOAD platgfx and RUN. To change how it looks or the level, RUN draw and open PLATFORM.TGF:
-- the map tab has PLATFORM.MAP. The program finds what it needs in the level by the tiles' flags (draw's keys 1 and 4 to 7 set them),
-- so tiles can be redrawn, moved and added, and the level made longer or changed:
--
--   flag 1    solid: the ground, the bricks, the blocks
--   flag 8    a coin: the tile is taken off the map and a turning coin put there (it is also the coin on the line at the top)
--   flag 16   a walker starts here (the tile is taken off the map)
--   flag 32   the player starts here (the tile is taken off the map; it is also the lives' picture on the line at the top)
--   flag 64   the goal: touching its column wins (the flag pole)
--
-- The sprites go by their numbers: 1 to 4 the player (standing, two steps running, jumping), 5 to 8 the coin turning, 9 and 10 a
-- walker's two steps, 11 a stomped walker; animation tables 1 to 4 are the coin turning from each of its frames.
--
--   the arrows (the D-pad)                  move
--   Z (the pad's right face button, "b")    jumps: hold it for a higher jump
--   X (the lower one, "a")                  runs
--   Enter (Start)                           plays again after the end
--   Escape (Select)                         leaves
--
-- Everything the game knows is in the global `game`, as in platform.lua.

-- ---- the rules' numbers ----

local TILE = 16

-- Speeds in pixels a frame, and changes of speed a frame: the C game's, which are in 256ths of a pixel (0x180 / 256 is 1.5). Sums of
-- 256ths are exact in Lua's floats, and the actors keep their positions in 256ths, so this game moves exactly as the C one does.
local WALK_MAX, RUN_MAX = 0x180 / 256, 0x2A0 / 256
local ACCEL, AIR_ACCEL = 0x14 / 256, 0x0E / 256
local FRICTION, AIR_FRICTION, SKID = 0x12 / 256, 0x04 / 256, 0x28 / 256
local GRAVITY, MAX_FALL = 0x38 / 256, 0x500 / 256
local JUMP_SPEED = 0x500 / 256                   -- about 3.5 tiles high with the button held ...
local JUMP_CUT = 0x180 / 256                     -- ... and let go, it rises no faster than this
local STOMP_BOUNCE = 0x4C0 / 256
local DEATH_HOP = 0x480 / 256
local ENEMY_SPEED = 0x50 / 256
local COYOTE_FRAMES = 6                          -- a jump is still allowed this many frames after walking off an edge
local JUMP_BUFFER_FRAMES = 6                     -- a jump pressed this many frames before landing still happens
local DYING_FRAMES, SQUASH_FRAMES, START_LIVES = 90, 24, 3
local SCORE_COIN, SCORE_STOMP, SCORE_WIN = 10, 100, 1000
local JUMP, RUN = "b", "a"                       -- the pad's right face button jumps and the lower one runs (Z and X), as in the C game

-- What happened in a frame, for the sounds: bits of game.events.
local EV_JUMP, EV_COIN, EV_STOMP, EV_DIE, EV_WIN, EV_GAMEOVER, EV_RESPAWN = 1, 2, 4, 8, 16, 32, 64

-- The sprites, the animation tables and the tiles' flags in the file.
local S_IDLE, S_RUN1, S_RUN2, S_JUMP = 1, 2, 3, 4      -- the player
local S_COIN = 5                                       -- 5 to 8: the coin as it turns
local S_ENEMY, S_SQUASHED = 9, 11                      -- 9 and 10: a walker's two steps; 11: one that was stomped
local A_COIN = 1                                       -- tables 1 to 4: the coin turning, from each of its frames
local F_COIN, F_WALKER, F_PLAYER, F_GOAL = 8, 16, 32, 64

-- ---- the files ----

gfx(16, 13)                                               -- tiles of 16 pixels, and 13 working tiles (256 on) for the yellow letters
loadgfx("platform.tgf")
loadmap("platform.map")
parallax(1, 0.5, 0)                                       -- the hills move at half the speed of the level, and not up and down
solidlayer(2)                                             -- the level's tiles stop the actors
layer(2)                                                  -- and the map functions work on it from here on

-- What is in the level: its size, and its marked tiles. The marks of the coins, the walkers and the player are taken off the map, and
-- the program puts its actors there; column by column, so that the coins and the walkers are in order from the left.
local level = {coins = {}, enemies = {}}                  -- where the coins are, and where the walkers start (in tiles)
local map = readmap("platform.map")[2]
local LEVEL_W, LEVEL_H = map.w, map.h
local LEVEL_PX = LEVEL_W * TILE
local START_X, START_Y, GOAL_X                            -- in tiles: where the player starts, and the column of the flag
for x = 0, LEVEL_W - 1 do
  for y = 0, LEVEL_H - 1 do
    local f = settileflags(map[y * LEVEL_W + x + 1] & 1023)   -- (an entry is the tile, plus 1024 and 2048 for its flips)
    if f & F_COIN ~= 0 then
      level.coins[#level.coins + 1] = {x = x, y = y}
    elseif f & F_WALKER ~= 0 then
      level.enemies[#level.enemies + 1] = {x = x, y = y}
    elseif f & F_PLAYER ~= 0 then
      START_X, START_Y = x, y
    end
    if f & (F_COIN | F_WALKER | F_PLAYER) ~= 0 then tile(x, y, 0) end
    if f & F_GOAL ~= 0 and not GOAL_X then GOAL_X = x end
  end
end
map = nil
if not START_X or not GOAL_X then
  error("platform.map: the level needs a tile with flag 32 (where the player starts) and one with flag 64 (the goal)")
end

-- ---- layer 3: the line at the top, and the messages ----

local T_COIN_ICON, T_LIFE_ICON = 0, 0                     -- the marks of a coin and of the player, for the coins and the lives
for n = 255, 1, -1 do
  local f = settileflags(n)
  if f & F_COIN ~= 0 then T_COIN_ICON = n end
  if f & F_PLAYER ~= 0 then T_LIFE_ICON = n end
end
newmap(20, 15, 3)
parallax(3, 0, 0)                                         -- it stays on the screen
font("SCORE0123456789GAMVYUWINPT!")                       -- white letters in tiles from 255 down that the file leaves empty
                                                          -- (none, if the file has them: the editor saves its own with it)
local yellow, free = {}, 256                              -- yellow[c]: the tile of a yellow c, a copy of the white one, in a working tile
for c in ("GAMEOVRYUWIN!"):gmatch(".") do
  yellow[c] = free
  tiledef(free, (tiledef((chartile(c))):gsub("\252", "Y")))   -- 252 is the font's white
  free = free + 1
end

-- ---- the actors ----

-- A body is something that moves and bumps into tiles: an actor (a), its speed (vx, vy, in pixels a frame), and its collision box
-- inside the 16 x 16 sprite (ox, oy, w, h), which actorbox gives the actor.
local function body(sprite, ox, oy, w, h)
  local b = {a = actor(sprite, 0, 0), vx = 0, vy = 0, ox = ox, oy = oy, w = w, h = h, on_ground = false}
  actorbox(b.a, ox, oy, w, h)
  actorlayer(b.a, 2)                                      -- in front of the hills and the level, behind the line at the top
  return b
end

game = {p = body(S_IDLE, 3, 2, 10, 14), enemies = {}, coin_taken = {}}
local g = game
for i = 1, #level.enemies do
  g.enemies[i] = body(S_ENEMY, 2, 4, 12, 12)
end
local coin_actor = {}
for i, c in ipairs(level.coins) do
  local a = actor(S_COIN, c.x * TILE, c.y * TILE)
  actorbox(a, 3, 3, 10, 10)                               -- a 10 x 10 coin in its tile
  actorlayer(a, 2)
  actoranim(a, A_COIN + (i - 1) % 4)
  coin_actor[i] = a
end

-- ---- moving bodies about the level ----

-- Is any pixel of the box in a solid tile? The level's two ends are walls (outside the map tilebox finds tile 0, which is not solid).
local function solid_box(l, t, w, h)
  return l < 0 or l + w > LEVEL_PX or tilebox(l, t, w, h) & 1 ~= 0
end

local function solid_px(x, y)
  return x < 0 or x >= LEVEL_PX or tileflag(x, y) & 1 ~= 0
end

local function left(b) return actorx(b.a) // 1 + b.ox end   -- the box's left and top, in whole pixels
local function top(b) return actory(b.a) // 1 + b.oy end

-- Sideways by vx, stopping against a wall; true if it is against one.
local function move_x(b)
  local hit = actormove(b.a, b.vx, 0) & 3
  local x, y = actorpos(b.a)
  local l, t = x // 1 + b.ox, y // 1 + b.oy
  if l < 0 then                                           -- the level's ends
    actorpos(b.a, -b.ox, y)
  elseif l + b.w > LEVEL_PX then
    actorpos(b.a, LEVEL_PX - b.w - b.ox, y)
  elseif hit ~= 0 then
    actorpos(b.a, x // 1, y)                              -- right up against the wall: actormove leaves a fraction if it was already there
  elseif not ((b.vx > 0 and solid_box(l + 1, t, b.w, b.h)) or (b.vx < 0 and solid_box(l - 1, t, b.w, b.h))) then
    return false
  end
  -- (Moving less than a pixel a frame, a body pressed against a wall does not bump into it every frame: it is against the wall when the
  -- next pixel over is solid, and then it has no sideways speed.)
  b.vx = 0
  return true
end

-- Up or down by vy. Landing puts it on the ground; a ceiling stops the rise.
local function move_y(b)
  if b.vy == 0 then return end
  local hit = actormove(b.a, 0, b.vy) & 12
  if hit == 0 then
    b.on_ground = false
    return
  end
  local x, y = actorpos(b.a)
  actorpos(b.a, x, y // 1)
  if hit == 8 then b.on_ground = true end
  b.vy = 0
end

-- Solid ground right under the feet? (Where the body is decides it, not whether it moved this frame: on the ground gravity adds only a
-- fraction of a pixel a frame, so a body at rest would flicker between standing and falling.)
local function standing(b)
  return b.vy >= 0 and solid_box(left(b), top(b) + 1, b.w, b.h)
end

local function fall(b)
  b.on_ground = standing(b)
  if b.on_ground then
    b.vy = 0
  else
    b.vy = math.min(b.vy + GRAVITY, MAX_FALL)
  end
end

local function approach(v, target, step)
  if v < target then return math.min(v + step, target) end
  return math.max(v - step, target)
end

local function sign(v) return v > 0 and 1 or v < 0 and -1 or 0 end

-- ---- the rules ----

local function place_player()
  local p = g.p
  p.vx, p.vy, p.on_ground = 0, 0, false
  p.facing_left, p.coyote, p.jump_buffer, p.anim = false, 0, 0, 0
  actorpos(p.a, START_X * TILE, START_Y * TILE)
end

local function place_enemies()
  for i, e in ipairs(g.enemies) do
    e.vx, e.vy, e.on_ground = -ENEMY_SPEED, 0, false
    e.alive, e.facing_left, e.squash = true, true, 0       -- (squash: frames left of looking squashed after a stomp)
    actorpos(e.a, level.enemies[i].x * TILE, level.enemies[i].y * TILE)
  end
end

local function game_init()
  g.state = "playing"                                     -- then "dying", "gameover" or "win"
  g.lives, g.score, g.coins = START_LIVES, 0, 0
  g.frame, g.timer, g.events, g.camera_x = 0, 0, 0, 0     -- frames played; the dying animation's; what happened (EV_ bits)
  for i = 1, #level.coins do g.coin_taken[i] = false end
  place_player()
  place_enemies()
end

local function kill_player()
  g.state = "dying"
  g.timer = DYING_FRAMES
  g.p.vx, g.p.vy = 0, -DEATH_HOP                          -- the classic hop upwards
  g.events = g.events | EV_DIE
end

local pad = {}                                            -- the buttons, read once a frame

local function read_pad()
  pad.left, pad.right = btn(0, "left"), btn(0, "right")
  pad.jump, pad.run = btn(0, JUMP), btn(0, RUN)
  pad.jump_pressed, pad.start_pressed = pressed(0, JUMP), pressed(0, "start")
end

local function update_player()
  local p = g.p
  p.on_ground = standing(p)

  -- A jump press is remembered for a few frames, and a jump is allowed for a few frames after leaving the ground.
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

  -- Sideways.
  local dir = (pad.right and 1 or 0) - (pad.left and 1 or 0)
  local max_speed = pad.run and RUN_MAX or WALK_MAX
  if dir == 0 then
    p.vx = approach(p.vx, 0, p.on_ground and FRICTION or AIR_FRICTION)
  else
    local step = p.on_ground and ACCEL or AIR_ACCEL
    if sign(p.vx) == -dir then
      step = p.on_ground and SKID or AIR_ACCEL * 2        -- turning round
    elseif sign(p.vx) == dir and math.abs(p.vx) > max_speed then
      step = FRICTION                                     -- faster than allowed: ease off
    end
    p.vx = approach(p.vx, dir * max_speed, step)
    p.facing_left = dir < 0
  end
  if p.on_ground then
    p.anim = p.vx ~= 0 and (p.anim + 1) % 256 or 0        -- (it counts up while running; the picture picks the step from it)
  end

  -- Jumping, and cutting the jump short when the button is let go.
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

  move_x(p)
  move_y(p)
  if actory(p.a) // 1 > LEVEL_H * TILE + TILE then kill_player() end   -- down a pit
end

local function update_enemies()
  local p = g.p
  for _, e in ipairs(g.enemies) do
    if not e.alive then
      if e.squash > 0 then e.squash = e.squash - 1 end
    else
      -- Walk; turn round at a wall or at the edge of a platform.
      if standing(e) then
        local front = e.vx < 0 and left(e) - 1 or left(e) + e.w
        if not solid_px(front, top(e) + e.h) then e.vx = -e.vx end
      end
      fall(e)
      if move_x(e) then e.vx = e.facing_left and ENEMY_SPEED or -ENEMY_SPEED end
      move_y(e)
      e.facing_left = e.vx < 0
      if actory(e.a) // 1 > LEVEL_H * TILE + TILE then
        e.alive = false                                   -- fell down a pit
      elseif g.state == "playing" and actorhit(p.a, e.a) then
        -- The player lands on it, or is hurt by it.
        if p.vy > 0 and top(p) + p.h <= top(e) + 8 then
          e.alive, e.squash = false, SQUASH_FRAMES
          p.vy = -STOMP_BOUNCE                            -- a bounce; the jump cut softens it if the button is not held
          p.on_ground = false
          g.score = g.score + SCORE_STOMP
          g.events = g.events | EV_STOMP
        else
          kill_player()
        end
      end
    end
  end
end

local function collect()
  local p = g.p
  for i = 1, #coin_actor do
    if not g.coin_taken[i] and actorhit(p.a, coin_actor[i]) then
      g.coin_taken[i] = true
      g.coins = g.coins + 1
      g.score = g.score + SCORE_COIN
      g.events = g.events | EV_COIN
    end
  end
  local l = left(p)                                       -- the flag pole: the whole height of one column of tiles
  if l < (GOAL_X + 1) * TILE and GOAL_X * TILE < l + p.w then
    g.state = "win"
    g.score = g.score + SCORE_WIN
    g.events = g.events | EV_WIN
  end
end

-- One frame of the game.
local function game_update()
  g.events = 0
  g.frame = g.frame + 1
  if g.state == "playing" then
    update_player()
    if g.state == "playing" then update_enemies() end
    if g.state == "playing" then collect() end
  elseif g.state == "dying" then
    local p = g.p                                         -- no collisions: it tumbles off the screen
    p.vy = p.vy + GRAVITY
    actorpos(p.a, actorx(p.a), actory(p.a) + p.vy)
    g.timer = g.timer - 1
    if g.timer <= 0 then
      g.lives = g.lives - 1
      if g.lives > 0 then
        place_player()
        place_enemies()
        g.state = "playing"
        g.events = g.events | EV_RESPAWN
      else
        g.state = "gameover"
        g.events = g.events | EV_GAMEOVER
      end
    end
  elseif pad.start_pressed then                           -- after a game over or a win
    game_init()
  end
  g.camera_x = math.max(0, math.min(LEVEL_PX - 320, actorx(g.p.a) // 1 + 8 - 160))
end

-- ---- the picture ----

local shown = {}                                          -- what the line at the top shows, so that it is written only when it changes

local function draw_hud()
  if shown.score == g.score and shown.coins == g.coins and shown.lives == g.lives and shown.state == g.state then return end
  shown.score, shown.coins, shown.lives, shown.state = g.score, g.coins, g.lives, g.state
  local was = layer(3)
  tilefill(0, 0, 20, 15, 0)
  text(1, 0, string.format("SCORE %06d", g.score % 1000000))
  tile(14, 0, T_COIN_ICON)
  text(15, 0, string.format("%02d", g.coins))
  tile(18, 0, T_LIFE_ICON)
  text(19, 0, tostring(g.lives))
  local headline = (g.state == "gameover" and "GAME OVER") or (g.state == "win" and "YOU WIN!")
  if headline then
    local x = (20 - #headline) // 2
    for i = 1, #headline do
      local t = yellow[headline:sub(i, i)]
      if t then tile(x + i - 1, 6, t) end
    end
    text(4, 7, "PRESS START")
  end
  layer(was)
end

local function draw()
  camera(g.camera_x, 0)
  local p = g.p
  local frame = S_IDLE
  if not p.on_ground or g.state == "dying" then
    frame = S_JUMP
  elseif p.anim > 0 then
    frame = (p.anim // 5) % 2 == 1 and S_RUN2 or S_RUN1
  end
  actortile(p.a, frame)
  actorflip(p.a, (p.facing_left and 1 or 0) + (g.state == "dying" and 2 or 0))   -- the art faces right; dying, it tumbles upside down
  for _, e in ipairs(g.enemies) do
    actorhide(e.a, not e.alive and e.squash == 0)
    actortile(e.a, e.alive and S_ENEMY + (g.frame // 8) % 2 or S_SQUASHED)
    actorflip(e.a, e.facing_left and 0 or 1)
  end
  for i, a in ipairs(coin_actor) do actorhide(a, g.coin_taken[i]) end
  draw_hud()
end

-- ---- the sound ----

local V_JUMP, V_COIN, V_STOMP, V_STOMP2, V_JINGLE = 1, 2, 3, 4, 5   -- the effects' voices; the music has 15 and 16

-- A note that ends by itself once it has decayed.
local function blip(v, kind, n, vol, d, decay)
  envelope(v, 0, decay, 0, 20)
  volume(v, vol)
  duty(v, d)
  tone(v, kind, n)
end

-- A note that slides from one frequency to another over some frames.
local function sweep(v, kind, from_hz, to_hz, frames, vol, d, decay)
  blip(v, kind, hz(from_hz), vol, d, decay)
  slide(v, hz(to_hz), frames * 1000 // 60)
end

-- Notes to play some frames from now.
local queued, sound_frame = {}, 0

local function later(frames, v, kind, n, vol, d, decay)
  queued[#queued + 1] = {sound_frame + frames, v, kind, n, vol, d, decay}
end

local function play_queued()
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

-- A little tune while playing: a lead and a bass. An eighth note is 8 frames (225 quarter notes a minute), as in the C game.
instrument(1, "pulse", {duty = 64, decay = 110, sustain = 0, release = 15, volume = 70, pan = 20})
instrument(2, "triangle", {decay = 380, sustain = 0, release = 30, volume = 120, pan = -20})
local LEAD = "t225 @1 L o5 l8 e r e r c e r g | r r < g r r r r r | > c r r < g r r e r | r a r b r a+ a r"
local BASS = "@2 L o3 l2 c c < g g a a f g"
local music_on = false

local function sounds()
  local ev = g.events
  if ev & EV_JUMP ~= 0 then sweep(V_JUMP, "pulse", 300, 700, 8, 200, 64, 130) end
  if ev & EV_COIN ~= 0 then
    later(0, V_COIN, "pulse", 83, 180, 32, 70)
    later(4, V_COIN, "pulse", 88, 180, 32, 220)
  end
  if ev & EV_STOMP ~= 0 then
    envelope(V_STOMP, 0, 90, 0, 10)
    volume(V_STOMP, 200)
    tone(V_STOMP, "buzz", hz(6000))
    sweep(V_STOMP2, "pulse", 400, 100, 8, 200, 128, 120)
  end
  if ev & EV_DIE ~= 0 then sweep(V_JINGLE, "triangle", 600, 90, 40, 255, 0, 700) end
  if ev & EV_WIN ~= 0 then
    for i, n in ipairs({72, 76, 79, 84}) do later((i - 1) * 7, V_JINGLE, "pulse", n, 200, 64, 200) end
    later(35, V_JINGLE, "pulse", 88, 200, 64, 700)
  end
  if ev & EV_GAMEOVER ~= 0 then
    for i, n in ipairs({60, 55, 52, 48}) do later((i - 1) * 14, V_JINGLE, "triangle", n, 255, 0, i < 4 and 300 or 900) end
  end
  if ev & EV_RESPAWN ~= 0 then
    later(0, V_COIN, "pulse", 72, 160, 64, 80)
    later(5, V_COIN, "pulse", 79, 160, 64, 160)
  end
  play_queued()
  if (g.state == "playing") ~= music_on then              -- the tune plays only while playing, from its start each time
    music_on = not music_on
    if music_on then music(LEAD, BASS) else music() end
  end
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
music()
silence()

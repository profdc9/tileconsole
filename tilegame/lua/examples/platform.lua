-- platform.lua: a small side-scrolling platformer. Run and jump to the flag at the end of the level, collect the coins, stomp the
-- walkers and keep out of the pits; three lives.
--
-- It is the C platformer (../../game: level.c, game.c, view.c, game_main.c) made again in Lua, with the same level, rules, art and
-- sounds, so that the two can be read side by side: a game in C on tilegfx, and the same game as a program on the game functions
-- (tiles and sprites drawn into strings, three map layers, actors that actormove stops at the walls, the camera, music in MML).
--
--   the arrows (the D-pad)                  move
--   Z (the pad's right face button, "b")    jumps: hold it for a higher jump
--   X (the lower one, "a")                  runs
--   Enter (Start)                           plays again after the end
--   Escape (Select)                         leaves
--
-- Everything the game knows is in the global `game` (as the C game keeps it in a game_t), so it can be looked at from the prompt when
-- the program has ended: game.score, game.p.vx, game.enemies[1].alive ...

-- ---- the rules' numbers ----

local TILE, LEVEL_W, LEVEL_H = 16, 120, 15
local LEVEL_PX = LEVEL_W * TILE                  -- 1920 pixels across
local GROUND_ROW = 12                            -- the grass, with dirt under it
local START_X, START_Y, GOAL_X = 2, GROUND_ROW, 115   -- in tiles: where the player starts, and the column of the flag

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

-- Tiles, sprites and animation tables.
local T_GRASS, T_DIRT, T_BRICK, T_BLOCK = 1, 2, 3, 4   -- the level's, all solid
local T_POLE_TOP, T_FLAG, T_POLE = 5, 6, 7             -- the flag pole's, which stop nothing
local T_COIN_ICON, T_LIFE_ICON = 8, 9                  -- for the line at the top
local T_FREE = 10                                      -- the background's tiles from here, then the yellow letters
local S_IDLE, S_RUN1, S_RUN2, S_JUMP = 1, 2, 3, 4      -- the player
local S_COIN = 5                                       -- 5 to 8: the coin as it turns
local S_ENEMY, S_SQUASHED = 9, 11                      -- 9 and 10: a walker's two steps; 11: one that was stomped
local A_COIN = 1                                       -- tables 1 to 4: the coin turning, from each of its frames

gfx(16)

-- ---- colours ----

-- Each picture is drawn with small numbers, as the C game's are with its 16-colour palettes, and each kind of picture turns them into
-- characters of its own: number n is the n-th character of the string, and that character's palette entry is the colour.
local TILE_CH, PLAYER_CH, ENEMY_CH, COIN_CH = "abcdefghijklmOP", "nopqrs", "tuvwxyz", "GHIJ"

local function colours(chars, list)
  for i = 1, #list do
    palette(chars:sub(i, i), list[i][1], list[i][2], list[i][3])
  end
end

palette(0, 110, 170, 250)                                          -- the backdrop: the sky
colours(TILE_CH, {{40, 110, 40}, {70, 170, 60}, {130, 210, 90},     -- grass: dark, middle, light
                  {110, 70, 40}, {150, 100, 60}, {185, 135, 85},     -- dirt
                  {150, 60, 40}, {190, 90, 60}, {220, 130, 90},      -- brick
                  {90, 60, 50},                                      -- mortar
                  {90, 90, 130}, {140, 140, 190}, {200, 200, 240},   -- block (and the pole)
                  {255, 210, 40}, {220, 40, 40}})                    -- the ball on the pole, the flag
colours(PLAYER_CH, {{40, 20, 60}, {240, 140, 40}, {200, 90, 30}, {255, 255, 255}, {20, 20, 40}, {80, 50, 140}})
colours(ENEMY_CH, {{50, 10, 30}, {190, 40, 90}, {230, 90, 130}, {255, 255, 255}, {20, 10, 30}, {120, 30, 70}, {255, 200, 210}})
colours(COIN_CH, {{150, 100, 0}, {255, 210, 40}, {255, 240, 140}, {255, 255, 220}})
colours("KLMN", {{96, 150, 150}, {70, 126, 120}, {250, 250, 255}, {205, 220, 245}})   -- the far hills, the near ones, a cloud, its shade
palette("Y", 255, 230, 80)                                         -- GAME OVER and YOU WIN!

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

-- The picture as a string for tiledef or sprdef, through the characters of its kind.
local function pack(chars)
  local s = {}
  for i = 1, 256 do
    local c = px[i]
    s[i] = c == 0 and "." or chars:sub(c, c)
  end
  return table.concat(s)
end

-- The C game's hash, in 32 bits as C's unsigned arithmetic has it (the & 0xFFFFFFFF keeps it so in a Lua of 64 bits too), so that
-- the specks of dirt fall where they do there; umod is C's unsigned h % n (Lua's 32-bit integers are signed: h can be negative).
local function noise(x, y, seed)
  local h = (x * 0x165667B1 + y * 0x27D4EB2F + seed * 0x85EBCA77) & 0xFFFFFFFF
  h = ((h ~ (h >> 13)) * 0x4BF19F61) & 0xFFFFFFFF
  return h ~ (h >> 16)
end

local function umod(h, n) return ((h >> 1) % n * 2 + (h & 1)) % n end

-- ---- the level's tiles ----

local function dirt(seed)
  for y = 0, 15 do
    for x = 0, 15 do
      local n = umod(noise(x, y, seed), 11)
      put(x, y, n == 0 and 4 or n == 1 and 6 or 5)        -- dark and light specks on brown
    end
  end
end

dirt(3)
tiledef(T_DIRT, pack(TILE_CH))

dirt(7)                                                   -- grass: dirt ...
for y = 0, 4 do
  for x = 0, 15 do put(x, y, y < 2 and 3 or 2) end        -- ... with grass on top ...
end
for x = 0, 15 do
  local len = 4 + umod(noise(x, 1, 3), 3)                 -- ... and a ragged lower edge of blades
  for y = 5, len do put(x, y, 1) end
  put(x, len, 1)
end
tiledef(T_GRASS, pack(TILE_CH))

clear(8)                                                  -- brick
for row = 0, 3 do
  local y0, shift = row * 4, row % 2 == 1 and 4 or 0
  for x = 0, 15 do
    put(x, y0, 9)                                         -- the light top edge of each row of bricks ...
    put(x, y0 + 3, 10)                                    -- ... and the mortar under it
  end
  for x = shift, 15, 8 do
    for y = y0, y0 + 2 do put(x, y, 10) end               -- the joints
  end
  for x = 0, 15 do
    if get(x, y0 + 2) == 8 then put(x, y0 + 2, 7) end     -- a darker band at the bottom
  end
end
tiledef(T_BRICK, pack(TILE_CH))

clear(12)                                                 -- block
for i = 0, 15 do
  put(i, 0, 13)
  put(0, i, 13)
  put(i, 15, 11)
  put(15, i, 11)
end
rect(4, 4, 8, 8, 11)                                      -- a sunken middle
rect(5, 5, 6, 6, 12)
tiledef(T_BLOCK, pack(TILE_CH))

for t = T_GRASS, T_BLOCK do settileflags(t, 1) end        -- solid

local function pole()                                     -- the flag pole: two pixels wide down the middle, light on the left, dark on the right
  clear()
  rect(7, 0, 1, 16, 13)
  rect(8, 0, 1, 16, 11)
end

pole()
tiledef(T_POLE, pack(TILE_CH))

pole()
for y = 1, 13 do                                          -- the flag: a pennant flying to the left, the way the player comes from
  local w = y <= 7 and y or 14 - y
  rect(7 - w, y, w, 1, 15)
end
tiledef(T_FLAG, pack(TILE_CH))

clear()                                                   -- the top of the pole ...
rect(7, 8, 1, 8, 13)
rect(8, 8, 1, 8, 11)
rect(6, 2, 4, 1, 14)                                      -- ... with a gold ball on it
rect(5, 3, 6, 4, 14)
rect(6, 7, 4, 1, 14)
rect(6, 3, 1, 2, 13)                                      -- and a glint
tiledef(T_POLE_TOP, pack(TILE_CH))

-- ---- the sprites ----

for frame = S_IDLE, S_JUMP do                             -- the player: a ball with an eye and two feet
  clear()
  ellipse(8, 8, 7, 7, 1)
  ellipse(8, 8, 6, 6, 2)
  for y = 0, 15 do
    for x = 0, 15 do
      if get(x, y) == 2 and (x - 8) + (y - 8) > 4 then put(x, y, 3) end   -- a shaded underside
    end
  end
  rect(9, 5, 3, 4, 4)                                     -- an eye, white ...
  rect(11, 6, 1, 2, 5)                                    -- ... with the pupil looking ahead
  if frame == S_IDLE then
    rect(4, 13, 3, 2, 6); rect(9, 13, 3, 2, 6)
  elseif frame == S_RUN1 then
    rect(2, 13, 3, 2, 6); rect(10, 12, 3, 2, 6)
  elseif frame == S_RUN2 then
    rect(5, 13, 3, 2, 6); rect(7, 13, 3, 2, 6)
  else
    rect(4, 12, 3, 2, 6); rect(9, 12, 3, 2, 6)            -- jumping: the feet tucked up
  end
  sprdef(frame, pack(PLAYER_CH))
end

local COIN_RX = {5, 3, 1, 3}                              -- how wide the coin is as it turns
for f = 1, 4 do
  local rx = COIN_RX[f]
  clear()
  ellipse(8, 8, rx + 1, 6, 1)
  ellipse(8, 8, rx, 5, 2)
  if rx > 2 then rect(8 - rx + 1, 4, 1, 4, 3) end         -- a highlight
  put(8, 6, 4)
  sprdef(S_COIN + f - 1, pack(COIN_CH))
end

for f = 0, 2 do                                           -- the walker
  clear()
  if S_ENEMY + f == S_SQUASHED then
    ellipse(8, 13, 7, 2, 1)
    ellipse(8, 13, 6, 1, 2)
    rect(4, 12, 2, 1, 4)
    rect(10, 12, 2, 1, 4)
  else
    ellipse(8, 10, 7, 6, 1)
    ellipse(8, 10, 6, 5, 2)
    for y = 4, 8 do
      for x = 3, 12 do
        if get(x, y) == 2 then put(x, y, 3) end           -- a lighter back
      end
    end
    rect(4, 6, 3, 3, 4)
    rect(9, 6, 3, 3, 4)
    put(4, 7, 5)                                          -- both pupils look left, the way it walks (it is mirrored going right)
    put(9, 7, 5)
    rect(5, 11, 6, 1, 7)                                  -- a mouth
    for leg = 0, 3 do rect(2 + leg * 3 + f, 14, 2, 2, 6) end   -- the legs, a pixel further on in the second step
  end
  sprdef(S_ENEMY + f, pack(ENEMY_CH))
end

for k = 0, 3 do                                           -- the coins turn, each from its own frame, so that they do not all turn together
  animdef(A_COIN + k, "loop", 8, {S_COIN + k % 4, S_COIN + (k + 1) % 4, S_COIN + (k + 2) % 4, S_COIN + (k + 3) % 4})
end

tiledef(T_COIN_ICON, sprdef(S_COIN))                      -- a coin and the player, as tiles for the line at the top
tiledef(T_LIFE_ICON, sprdef(S_IDLE))

-- ---- layer 1: hills and clouds, far away ----

-- One picture of 512 x 240 pixels, cut into tiles; a tile that comes again (the sky, the inside of a hill) is the same tile.
local CLOUDS = {{60, 40, 14}, {76, 36, 18}, {94, 42, 12}, {230, 62, 12}, {246, 58, 16}, {262, 64, 11},   -- x, y, radius
                {380, 34, 13}, {396, 30, 17}, {414, 37, 12}, {470, 70, 10}, {484, 66, 13}}

local function trunc(v)                                   -- toward 0, as C's (int) is
  if v < 0 then return -math.floor(-v) end
  return math.floor(v)
end

-- Draws the background on layer 1; returns the first tile it left free.
local function background()
  local far, near = {}, {}                                -- the tops of the two lines of hills, along the picture
  for x = 0, 511 do
    local t = 2 * math.pi * x / 512
    far[x] = 150 + trunc(18 * math.sin(2 * t) + 10 * math.sin(3 * t + 1))
    near[x] = 178 + trunc(14 * math.sin(t + 2) + 6 * math.sin(5 * t))
  end
  newmap(32, 15, 1)
  layer(1)
  local made, n = {}, T_FREE                              -- the tiles made so far: made[the tile's string] is its number
  for ty = 0, 14 do
    for tx = 0, 31 do
      local x0, y0 = tx * 16, ty * 16
      local clouds, highest = {}, 999                     -- the clouds that reach into this tile, and the highest hill top over it
      for _, c in ipairs(CLOUDS) do
        if c[1] + c[3] >= x0 and c[1] - c[3] <= x0 + 15 and c[2] + c[3] // 2 >= y0 and c[2] - c[3] // 2 <= y0 + 15 then
          clouds[#clouds + 1] = c
        end
      end
      for x = x0, x0 + 15 do highest = math.min(highest, far[x]) end
      if #clouds > 0 or y0 + 15 >= highest then           -- (above the hills with no cloud it is all sky: tile 0)
        local s, i = {}, 0
        for y = y0, y0 + 15 do
          for x = x0, x0 + 15 do
            local c = "."                                 -- the sky: the backdrop shows through
            if y >= near[x] then
              c = "L"
            elseif y >= far[x] then
              c = "K"
            else
              for _, cl in ipairs(clouds) do
                local dx, dy = x - cl[1], (y - cl[2]) * 2
                if dx * dx + dy * dy <= cl[3] * cl[3] then
                  c = y > cl[2] + cl[3] // 4 and "N" or "M"   -- the lower part of a cloud is shaded
                  break
                end
              end
            end
            i = i + 1
            s[i] = c
          end
        end
        s = table.concat(s)
        if s:find("[^.]") then
          if not made[s] then
            made[s] = n
            tiledef(n, s)
            n = n + 1
          end
          tile(tx, ty, made[s])
        end
      end
    end
  end
  wrap(true)                                              -- it goes round and round ...
  parallax(1, 0.5, 0)                                     -- ... at half the speed of the level, and not up and down
  return n
end

local free = background()

-- ---- layer 3: the line at the top, and the messages ----

newmap(20, 15, 3)
parallax(3, 0, 0)                                         -- it stays on the screen
font("SCORE0123456789GAMVYUWINPT!")                       -- white letters, in tiles from 255 down
local yellow = {}                                         -- yellow[c]: the tile of a yellow c, a copy of the white one
for c in ("GAMEOVRYUWIN!"):gmatch(".") do
  yellow[c] = free
  tiledef(free, (tiledef((chartile(c))):gsub("\252", "Y")))   -- 252 is the font's white
  free = free + 1
end

-- ---- layer 2: the level, built as the C game's level.c builds it ----

local level = {coins = {}, enemies = {}}                  -- where the coins are, and where the walkers start (in tiles)
newmap(LEVEL_W, LEVEL_H, 2)
solidlayer(2)                                             -- its tiles stop the actors
layer(2)                                                  -- and the map functions work on it from here on

local function ground(x0, x1)
  tilefill(x0, GROUND_ROW, x1 - x0 + 1, 1, T_GRASS)
  tilefill(x0, GROUND_ROW + 1, x1 - x0 + 1, 2, T_DIRT)
end

local function bricks(x0, x1, y) tilefill(x0, y, x1 - x0 + 1, 1, T_BRICK) end
local function tower(x, h) tilefill(x, GROUND_ROW - h, 1, h, T_BLOCK) end   -- a column of blocks standing on the ground

local function coins(x0, x1, y)
  for x = x0, x1 do level.coins[#level.coins + 1] = {x = x, y = y} end
end

local function enemy(x, y) level.enemies[#level.enemies + 1] = {x = x, y = y} end   -- (the tile it stands on the top of)

-- 1. A flat start with a few coins and a brick platform.
ground(0, 24)
coins(8, 10, 10)
bricks(14, 17, 9)                                         -- three tiles up: it needs a held jump, and leaves room to jump under it
coins(14, 17, 8)
enemy(18, GROUND_ROW)
-- 2. A short gap, then a staircase of blocks.
ground(28, 44)
for i = 0, 3 do tower(33 + i, i + 1) end
coins(33, 36, 6)
enemy(41, GROUND_ROW)
-- 3. A wide gap crossed by a floating platform.
ground(49, 62)
bricks(45, 46, 11)
coins(45, 46, 10)
enemy(54, GROUND_ROW)
enemy(58, GROUND_ROW)
-- 4. A pit with a single stepping stone, and a wall to jump.
ground(67, 82)
bricks(63, 64, 11)
coins(63, 64, 9)
tower(72, 2)
coins(71, 73, 8)
enemy(74, GROUND_ROW)
-- 5. High platforms.
ground(85, 99)
bricks(86, 89, 9)
bricks(91, 94, 7)
coins(86, 89, 8)
coins(91, 94, 6)
enemy(96, GROUND_ROW)
-- 6. The last stairs, and the flag.
ground(103, 119)
for i = 0, 4 do tower(106 + i, i + 1) end
coins(108, 111, 5)
tile(GOAL_X, 1, T_POLE_TOP)                               -- the flag pole stands on the ground in the goal column; touching it wins
tile(GOAL_X, 2, T_FLAG)
tilefill(GOAL_X, 3, 1, GROUND_ROW - 3, T_POLE)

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
  actorpos(p.a, START_X * TILE, START_Y * TILE - 16)
end

local function place_enemies()
  for i, e in ipairs(g.enemies) do
    e.vx, e.vy, e.on_ground = -ENEMY_SPEED, 0, false
    e.alive, e.facing_left, e.squash = true, true, 0       -- (squash: frames left of looking squashed after a stomp)
    actorpos(e.a, level.enemies[i].x * TILE, level.enemies[i].y * TILE - 16)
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

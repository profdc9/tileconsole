-- platmake.lua: makes platform.tgf and platform.map, platgfx.lua's pictures and level, from platform.lua's drawing and level. The code
-- below is platform.lua's, with the coins and the walkers' and the player's starts put into the level as marked tiles (platgfx.lua
-- finds them by their flags) instead of kept in tables. RUN it in the folder the files are to go into: it writes over them. The test
-- (test_lua) runs it and checks that it makes the two files in examples/ exactly, so they can always be made again from here.
--
-- What is in the files:
--   platform.tgf   the palette, tiles 1 to 119 and their flags, sprites 1 to 11 and animation tables 1 to 4
--                  (tiles 1 to 4 the ground, bricks and blocks, flag 1: solid; 5 to 7 the flag pole, flag 64: the goal; 8 the coin's
--                  mark, flag 8; 9 the player's start, flag 32; 10 a walker's start, flag 16; 11 on the hills and clouds)
--   platform.map   layer 1, the hills and clouds (32 x 15, it wraps), and layer 2, the level (120 x 15)

local TILE, LEVEL_W, LEVEL_H = 16, 120, 15
local GROUND_ROW = 12                                  -- the grass, with dirt under it
local START_X, START_Y, GOAL_X = 2, GROUND_ROW, 115   -- in tiles: the tile the player starts on the top of, and the column of the flag

local T_GRASS, T_DIRT, T_BRICK, T_BLOCK = 1, 2, 3, 4   -- the level's, all solid
local T_POLE_TOP, T_FLAG, T_POLE = 5, 6, 7             -- the flag pole's, the goal
local T_COIN_MARK, T_PLAYER_MARK, T_WALKER_MARK = 8, 9, 10   -- marks that platgfx.lua takes off the map, putting actors there
local T_FREE = 11                                      -- the background's tiles from here
local S_IDLE, S_RUN1, S_RUN2, S_JUMP = 1, 2, 3, 4      -- the player
local S_COIN = 5                                       -- 5 to 8: the coin as it turns
local S_ENEMY, S_SQUASHED = 9, 11                      -- 9 and 10: a walker's two steps; 11: one that was stomped
local A_COIN = 1                                       -- tables 1 to 4: the coin turning, from each of its frames
local F_COIN, F_WALKER, F_PLAYER, F_GOAL = 8, 16, 32, 64   -- the marks' flags, as platgfx.lua reads them (1, solid, is set below)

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

tiledef(T_COIN_MARK, sprdef(S_COIN))                      -- the marks of a coin, of where the player starts and of where a walker starts:
tiledef(T_PLAYER_MARK, sprdef(S_IDLE))                    -- their pictures, so that the map editor shows them where they will be
tiledef(T_WALKER_MARK, sprdef(S_ENEMY))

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

-- ---- layer 2: the level, built as the C game's level.c builds it, with the coins and the starts as marked tiles ----

newmap(LEVEL_W, LEVEL_H, 2)
layer(2)                                                  -- the map functions work on it from here on

local function ground(x0, x1)
  tilefill(x0, GROUND_ROW, x1 - x0 + 1, 1, T_GRASS)
  tilefill(x0, GROUND_ROW + 1, x1 - x0 + 1, 2, T_DIRT)
end

local function bricks(x0, x1, y) tilefill(x0, y, x1 - x0 + 1, 1, T_BRICK) end
local function tower(x, h) tilefill(x, GROUND_ROW - h, 1, h, T_BLOCK) end   -- a column of blocks standing on the ground

local function coins(x0, x1, y)
  tilefill(x0, y, x1 - x0 + 1, 1, T_COIN_MARK)
end

local function enemy(x, y) tile(x, y - 1, T_WALKER_MARK) end   -- (y: the tile it stands on the top of)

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
tile(START_X, START_Y - 1, T_PLAYER_MARK)                 -- where the player starts, on the ground

-- ---- the marks' flags, and the files ----

settileflags(T_COIN_MARK, F_COIN)
settileflags(T_WALKER_MARK, F_WALKER)
settileflags(T_PLAYER_MARK, F_PLAYER)
for t = T_POLE_TOP, T_POLE do settileflags(t, F_GOAL) end
savegfx("platform.tgf")
savemap("platform.map")                                   -- (layers 1 and 2: the only ones with a map)
print("platform.tgf and platform.map made: tiles 1 to " .. (free - 1))

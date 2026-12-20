-- DRAW: the sprite, tile and map editor. It draws the tiles, sprites, palette, tile flags and animation tables of a graphics file (TGF: what loadgfx
-- reads and savegfx writes), and the maps of a level with its tiles (a map file of its own, of up to four layers: what loadmap reads). RUN it and
-- give the graphics file's name; a file that is not there is made, with tiles of 8 or 16 pixels.
--
-- The mouse: the left button draws with colour A, the right one with colour B (see-through at first, so it rubs out), the middle one picks up the
-- colour under it. Click a tile or sprite in the sheet on the right to draw it (or one of its group of four, 4n to 4n + 3, shown two by two beside
-- its preview), a colour in the palette to make it A (left) or B (right), a letter along the bottom for what it stands for. The wheel turns the sheet's pages (tiles of 16 pixels), and changes colour A over the palette and an
-- animation frame's time over the frames. Without a mouse the arrow keys move the pointer (a pixel at a time over the drawing), space is the left
-- button and Enter the right one.
--
-- Keys: P pen  F fill  L line  R rectangle  B box (filled)  K pick a colour up  (a line, rectangle or box from the keys: space at each end)
--       X flip across  Y flip up and down  T turn  W A S D shift (round)  C copy  V paste  Delete clear  Z undo  Shift+Z redo  G grid
--       U what the see-through pixels show: grey checks, dark checks, black, white, yellow, red, blue (Shift+U, or the right button, back)
--       , . the tile before, after  [ ] colour A before, after  E edit colour A's red, green and blue (arrows, Page Up and Down; Enter ends)
--       1 to 8 the tile's flags (1 solid, 2 one-way, 3 trigger, 4 to 8 the game's own)
--       F1 tiles  F2 sprites  F3 animation tables: < > the table, M its mode, + add the sprite, - take the frame out, [ ] the frame's time
--       F4 the map (below)
--       F5 or ? these keys, a page of them (more than one: Page Up and Down, the arrows, the wheel or a click turn them; F5, ? or Escape goes back)
--       Ctrl+S save (the graphics, and the map if it changed)  Ctrl+O open another file  Escape leave
--
-- The map (F4): the map file is the graphics file's name with .MAP (Ctrl+O there opens another), made with a layer of 64 x 32 tiles (32 x 16 of 16
-- pixels) if it is not there. The left button puts down tile A, the tile being drawn (click one in the sheet, or , . to change it), the right one
-- tile B (0 at first: it rubs out; the right button in the sheet, or [ ]); the middle one picks a tile up from the map as A. The same tools as the
-- drawing, on the map's cells, and two of its own: C copies the cells from one corner to the other (drag over them, or space at each end; the
-- right button cuts them, tile B in their place), and the copy is then pasted (V) where its top left is the pointer, which it follows: the left
-- button puts all of it down, the right one all but its tile 0s, which leave what is there. X and Y flip A as it is put down (with V, the copy).
-- W A S D scroll (Shift: a page), as does the wheel; Home goes to the top left.
-- 1 to 4 the layer to draw (a new one is the size of the one before); N its size, typed (0 takes it away); M whether it wraps; Delete clears it;
-- O shows the layer behind under it, or not; G the grid; Z undo (the map's own). The layer behind shows through the see-through pixels; where
-- there is none, U's background does.
--
-- The editor's text needs some letters in the file's tiles: if the file has none, it puts them in tiles that are empty (transparent, no flags), and
-- they are saved with the file; if there are not enough empty tiles, it uses working tiles, which are never saved. Its colours are the standard
-- ones, 248 to 255.

local CHARS = " ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789#*<>+-[]:./?!_,"

-- The keys tab (F4): a line each, "=" before a heading; 19 characters at most, all of them in CHARS. A heading and its lines stay together, in a
-- column of their own if they do not fit in what is left of one (two columns on a page with tiles of 8 pixels, one with tiles of 16).
local KEYS = {
  "=MOUSE",
  "LEFT   DRAW WITH A",
  "RIGHT  DRAW WITH B",
  "MIDDLE PICK COLOUR",
  "WHEEL  PAGE/COLOUR",
  "=NO MOUSE",
  "ARROWS MOVE POINTER",
  "SPACE  LEFT BUTTON",
  "ENTER  RIGHT BUTTON",
  "=TOOLS",
  "P PEN   F FILL",
  "L LINE  R RECTANGLE",
  "B BOX   K PICK",
  "=WHOLE TILE/SPRITE",
  "X FLIP ACROSS",
  "Y FLIP UP/DOWN",
  "T TURN  C COPY",
  "V PASTE DEL CLEAR",
  "WASD SHIFT ROUND",
  "Z UNDO",
  "SHIFT+Z REDO",
  "=VIEW",
  "G GRID",
  "U BACKGROUND",
  "=COLOURS",
  "[ ] COLOUR A -/+",
  "E   EDIT COLOUR A",
  "=EDITING COLOUR A",
  "LEFT RIGHT R/G/B",
  "UP DOWN    BY 1",
  "PGUP PGDN  BY 16",
  "ENTER      DONE",
  "=TILE OR SPRITE",
  ", .  BEFORE/AFTER",
  "1-8 FLAGS: 1 SOLID",
  "2 ONE-WAY 3 TRIGGER",
  "4-8 FOR THE GAME",
  "=TABS",
  "F1 TILES F2 SPRITES",
  "F3 ANIMATION F4 MAP",
  "F5 OR ? THESE KEYS",
  "TAB THE NEXT ONE",
  "=ANIMATION F3",
  "+ ADD   - TAKE OUT",
  "[ ] FRAME TIME",
  "M MODE  < > TABLE",
  "=MAP F4",
  "LEFT/RIGHT TILE A/B",
  "MIDDLE PICK A TILE",
  "X Y FLIP TILE A",
  "[ ] TILE B -/+",
  "WASD WHEEL SCROLL",
  "SHIFT+WASD A PAGE",
  "HOME TOP LEFT",
  "=MAP LAYERS",
  "1-4 LAYER  N SIZE",
  "O LAYER BEHIND",
  "M LAYER WRAPS",
  "DEL CLEAR LAYER",
  "CTRL+O OTHER MAP",
  "=MAP COPY/PASTE",
  "C COPY  RIGHT: CUT",
  "V PASTE  X Y FLIP",
  "RIGHT: SKIP TILE 0",
  "=FILE",
  "CTRL+S SAVE",
  "CTRL+O OPEN ANOTHER",
  "ESC    LEAVE",
}
local BLACK, DARK, GREY, LIGHT, WHITE, YELLOW, RED, BLUE = 248, 249, 250, 251, 252, 253, 254, 255

-- ---- the file ----

-- A TGF file's tile size: nil if there is no such file, false if it is not a TGF file.
local function tgf_size(name)
  local f = io.open(name, "r")
  if not f then return nil end
  local h = f:read(16)
  f:close()
  if h and #h == 16 and h:sub(1, 8) == "TGACTGF1" and (h:byte(13) == 8 or h:byte(13) == 16) then
    return h:byte(13)
  end
  return false
end

-- The file to draw, asked for on the text screen: its name, its tile size and whether it is there; nil if it cannot be.
local function ask_file(default)
  io.write("File to draw (Enter: " .. default .. "): ")
  local name = io.read()
  if not name or name == "" then name = default end
  local size = tgf_size(name)
  if size == false then
    print(name .. " is not a graphics file (TGF).")
    return nil
  end
  if size then return name, size, true end
  io.write("A new file. Tiles of 8 or 16 pixels (Enter: 8): ")
  local s = io.read()
  return name, (s == "16") and 16 or 8, false
end

-- ---- the state ----

local S, Z, CELLS                  -- the tile size; the drawing's zoom (128 pixels across) and its cells a side
local SHEETC                       -- the sheet's columns and rows on the screen (all 256 tiles of 8 pixels, a page of 64 of 16)
local W_CANVAS, W_PAL, W_SHEET, W_FRAMES, W_FONT   -- working tiles: the drawing, the palette, the copies of sprites, of frames, a font
local T_BLANK, T_PANEL, T_SEL, T_POINTER, T_FRAME, T_BOX0, T_BOX1, T_A, T_B, T_CHECK
local T_OUT, T_GRID, T_FRAMEB, T_DIRTY, T_MARK  -- the map: outside a layer, its grid; tile B's frame in the sheet; unsaved (the number, with
                                                -- tiles of 16); the cells being copied, or pasted
local VW, VH                       -- the map's view: its cells across and down
local file, dirty
local tab = "tile"                 -- "tile", "spr", "anim" (the sprites, and their animation tables) or "map"
local cur = {tile = 1, spr = 0}    -- the tile and the sprite being drawn
local top = {tile = 0, spr = 0}    -- the sheet's first row on the screen
local A, B = 70, 0                 -- the colours of the left and right buttons (70 is "F", white at first)
local tool = "P"
local grid = true
-- What the see-through pixels show (U changes it): the two colours of the checks (one colour twice: no checks), and the grid's colour.
local BACKS = {
  {"GREY CHECKS", GREY, LIGHT, DARK},
  {"DARK CHECKS", BLACK, DARK, GREY},
  {"BLACK", BLACK, BLACK, DARK},
  {"WHITE", WHITE, WHITE, DARK},
  {"YELLOW", YELLOW, YELLOW, DARK},
  {"RED", RED, RED, DARK},
  {"BLUE", BLUE, BLUE, DARK},
}
local back = 1
local pix, over = {}, {}           -- the pixels of what is being drawn (1 = top left), and what a line or box being dragged puts over them
local rowN, rowG = {}, {}          -- the drawing's rows as the screen shows them: a plain row and a grid line, for each pixel row
local undo, redo = {}, {}
local clip                         -- what C copied
local msg, msg_until = "", 0
local mx, my = 160, 120            -- the pointer
local stroke                       -- the drawing going on (a button held on the drawing)
local pending                      -- a line or box started from the keys: its first end
local rgb_edit, chan = false, 1    -- the colour A editor, and which of red, green, blue
local rgb_before                   -- colour A as it was when the editor opened
local ask                          -- a question on the status line: {yes = what Y does, no = what N does}
local input                        -- a line being typed on the status line: {label =, text =, done = what Enter does with it, fresh =}
local anim_n, anim_sel = 1, 1      -- the animation table, and its frame
local actor_id                     -- the preview of the sprite (or the animation playing)
local group_id                     -- the sprite's group of four: an actor of two by two sprites, as a game would show them
local quit = false
local keys_page                    -- the page of the keys tab being shown (F4), over the tab `tab`; nil when it is not
local key_places, key_pages        -- where each line of KEYS goes, {page, x, y}, and how many pages there are
local shown_status                 -- what the status line shows (nil: it must be drawn again)
-- The map (F4): {name = its file, layers = {[n] = {w =, h =, wrap =, and its w * h entries}}}, as readmap gives it; nil until the tab is opened.
local map, map_dirty
local lay = 1                      -- the layer being drawn
local vx, vy = 0, 0                -- the layer's cell at the view's top left
local mapB, mflip = 0, 0           -- the right button's tile; the flips tile A is put down with (1 across, 2 up and down)
local behind = true                -- the layer behind shown under the one being drawn
local map_over = {}                -- what a line or box being dragged puts over the layer: its entries by index
local map_undo, map_redo = {}, {}
local mstroke, mpending            -- the map's drawing going on; a line or box started from the keys

-- The working tiles, from 256: where each part begins (with 64 for letters if the file has no room for them). Returns how many there are.
local function plan(size, font_tiles)
  S = size
  Z = 128 // S
  CELLS = 128 // S
  SHEETC = 128 // S
  W_CANVAS = 256
  W_PAL = W_CANVAS + CELLS * CELLS
  W_SHEET = W_PAL + (128 // S) * (64 // S)
  W_FRAMES = W_SHEET + SHEETC * SHEETC
  local u = W_FRAMES + 32
  T_BLANK, T_PANEL, T_SEL, T_POINTER, T_FRAME, T_BOX0, T_BOX1, T_A, T_B, T_CHECK = u, u + 1, u + 2, u + 3, u + 4, u + 5, u + 6, u + 7, u + 8, u + 9
  T_OUT, T_GRID, T_FRAMEB, T_DIRTY, T_MARK = u + 10, u + 11, u + 12, u + 13, u + 14
  VW, VH = 192 // S, 192 // S
  W_FONT = u + 16
  return W_FONT + font_tiles - 256
end

local function ch(c) return string.char(c) end
local function solid(c) return string.rep(ch(c), S * S) end

local function checker()
  local t, b = {}, BACKS[back]
  for y = 0, S - 1 do
    for x = 0, S - 1 do
      t[#t + 1] = ch(((x // 4) + (y // 4)) % 2 == 0 and b[2] or b[3])
    end
  end
  return table.concat(t)
end

-- The map's grid: a line along the top and the left of each cell, in the background's grid colour, see-through elsewhere.
local function grid_tile()
  local t, g = {}, BACKS[back][4]
  for y = 0, S - 1 do
    for x = 0, S - 1 do t[#t + 1] = ch((x == 0 or y == 0) and g or 0) end
  end
  return table.concat(t)
end

-- A square the size of a tile: an edge a pixel wide, and inside it.
local function box(edge, inside)
  local t = {}
  for y = 0, S - 1 do
    for x = 0, S - 1 do
      local e = x == 0 or y == 0 or x == S - 1 or y == S - 1
      t[#t + 1] = ch(e and edge or inside)
    end
  end
  return table.concat(t)
end

local ARROW = {"X.......", "XX......", "XWX.....", "XWWX....", "XWWWX...", "XWXX....", "XX.XX...", "....X..."}
local function arrow()
  local t, k = {}, S // 8
  for y = 0, S - 1 do
    local r = ARROW[y // k + 1]
    for x = 0, S - 1 do
      local c = r:sub(x // k + 1, x // k + 1)
      t[#t + 1] = ch(c == "X" and BLACK or c == "W" and WHITE or 0)
    end
  end
  return table.concat(t)
end

-- ---- text ----

-- Text on layer 2 at the pixel x, y (in characters of a tile each), after clearing `width` characters there.
local function say(x, y, s, width)
  layer(2)
  local cx, cy = x // S, y // S
  if width and width > 0 then tilefill(cx, cy, width, 1, T_BLANK) end
  text(cx, cy, s:upper())
end

local function status(s, seconds)
  msg, msg_until = s, millis() + (seconds or 2) * 1000
end

-- A question on the status line: Y does `yes`, N `no` (if there is one), Escape neither.
local function confirm(question, yes, no)
  ask = {yes = yes, no = no}
  status(question, 3600)
end

-- A line to type on the status line, starting as `text` (the first key typed takes its place); Enter gives it to `done`, Escape gives it up.
local function prompt(label, text, done)
  input = {label = label, text = text, done = done, fresh = true}
end

-- ---- the drawing ----

local function kind() return (tab == "tile" or tab == "map") and "tile" or "spr" end   -- (the map is drawn with the tiles)
local function item() return cur[kind()] end

local function item_string()
  if kind() == "tile" then return tiledef(cur.tile) end
  return sprdef(cur.spr)
end

local function load_pix()
  local s = item_string()
  for i = 1, S * S do pix[i] = s:byte(i) end
  over = {}
end

local function px_at(x, y)
  local i = y * S + x + 1
  return over[i] or pix[i]
end

local function make_row(sy)
  local n, g, b = {}, {}, BACKS[back]
  local gc = ch(b[4])
  for sx = 0, S - 1 do
    local c = px_at(sx, sy)
    if c == 0 then c = (sx + sy) % 2 == 0 and b[2] or b[3] end
    local cc = ch(c)
    n[#n + 1] = grid and gc .. string.rep(cc, Z - 1) or string.rep(cc, Z)
    g[#g + 1] = string.rep(grid and gc or cc, Z)
  end
  rowN[sy], rowG[sy] = table.concat(n), table.concat(g)
end

local function render_cell(cx, cy)
  local t, x0 = {}, cx * S + 1
  for py = 0, S - 1 do
    local Y = cy * S + py
    local r = (grid and Y % Z == 0) and rowG[Y // Z] or rowN[Y // Z]
    t[#t + 1] = r:sub(x0, x0 + S - 1)
  end
  tiledef(W_CANVAS + cy * CELLS + cx, table.concat(t))
end

local function draw_canvas()
  for sy = 0, S - 1 do make_row(sy) end
  for cy = 0, CELLS - 1 do
    for cx = 0, CELLS - 1 do render_cell(cx, cy) end
  end
end

-- One pixel changed: the cells that show it.
local function draw_pixel(x, y)
  make_row(y)
  for cy = (y * Z) // S, ((y + 1) * Z - 1) // S do
    for cx = (x * Z) // S, ((x + 1) * Z - 1) // S do render_cell(cx, cy) end
  end
end

-- ---- the screen ----

local function fill1(x, y, w, h, t)   -- layer 1, in pixels
  layer(1)
  tilefill(x // S, y // S, w // S, h // S, t)
end

-- The tabs, and the number of the tile or sprite being drawn at the right: "#081*" with tiles of 8 (* something not saved); with tiles of 16 there is
-- room for "081" only after the tabs (the keys tab is "?"), on red when something is not saved.
local TABS = {"TIL", "SPR", "ANI", "MAP", "KEY"}
local function tab_name(i) return (i == 5 and S == 16) and "?" or TABS[i] end

local function draw_tabs()
  local on = keys_page and 5 or ({tile = 1, spr = 2, anim = 3, map = 4})[tab]
  for i = 1, 5 do
    fill1((i - 1) * 4 * S, 0, #tab_name(i) * S, S, on == i and T_SEL or T_PANEL)
    say((i - 1) * 4 * S, 0, tab_name(i))
  end
  local unsaved = dirty or map_dirty
  if S == 8 then
    local num = string.format("#%03d", item()) .. (unsaved and "*" or " ")
    say(320 - #num * S, 0, num, #num)
  else
    fill1(320 - 3 * S, 0, 3 * S, S, unsaved and T_DIRTY or T_PANEL)
    say(320 - 3 * S, 0, string.format("%03d", item()), 3)
  end
end

-- The frame round the tile or sprite being drawn in the sheet (and, on the map, round tile B).
local function draw_selection()
  layer(3)
  tilefill(192 // S, 16 // S, SHEETC, SHEETC, T_BLANK)
  local function frame(n, t)
    local row = n // SHEETC - top[kind()]
    if row >= 0 and row < SHEETC then tile(192 // S + n % SHEETC, 16 // S + row, t) end
  end
  if tab == "map" and mapB ~= item() then frame(mapB, T_FRAMEB) end
  frame(item(), T_FRAME)
end

local function sheet_copy(n)          -- a sprite into its place on the sheet, if it is on the screen
  local row = n // SHEETC - top.spr
  if kind() == "spr" and row >= 0 and row < SHEETC then
    tiledef(W_SHEET + row * SHEETC + n % SHEETC, sprdef(n))
  end
end

-- The sheet and the previews are on layer 2, over a checker on layer 1 that shows what is see-through.
local function draw_sheet()
  layer(1)
  tilefill(192 // S, 16 // S, SHEETC, SHEETC, T_CHECK)
  layer(2)
  for row = 0, SHEETC - 1 do
    for col = 0, SHEETC - 1 do
      local n = (top[kind()] + row) * SHEETC + col
      local t = n
      if kind() == "spr" then
        t = W_SHEET + row * SHEETC + col
        tiledef(t, sprdef(n))
      end
      tile(192 // S + col, 16 // S + row, t)
    end
  end
  draw_selection()
end

local function draw_colours()
  tiledef(T_A, A == 0 and checker() or solid(A))
  tiledef(T_B, B == 0 and checker() or solid(B))
  layer(1)
  tile(0, 144 // S, T_A)
  tile(64 // S, 144 // S, T_B)
  say(16, 144, string.format("%03d", A), 3)
  say(80, 144, string.format("%03d", B), 3)
  local r, g, b = palette(A)
  for k = 1, 3 do
    fill1(128 + (k - 1) * 4 * S, 144, 4 * S, S, (rgb_edit and chan == k) and T_SEL or T_PANEL)
  end
  say(128, 144, string.format("R%03dG%03dB%03d", r, g, b), 12)
end

-- The letters along the bottom, a row each 16 pixels down from 160: the tools, then what they do to the whole tile.
local BUTTONS = {{"P", "F", "L", "R", "B", "K"}, {"X", "Y", "T", "C", "V"}, {"W", "A", "S", "D"}, {"Z", "G", "E", "U"}}

local function draw_buttons()
  for i, t in ipairs(BUTTONS[1]) do
    fill1(128 + (i - 1) * 2 * S, 160, S, S, tool == t and T_SEL or T_PANEL)
  end
  fill1(128 + 2 * S, 208, S, S, grid and T_SEL or T_PANEL)
  for r, row in ipairs(BUTTONS) do
    say(128, 160 + (r - 1) * 16, table.concat(row, " "), 12)
  end
end

local function draw_flags()
  layer(1)
  if tab ~= "tile" then
    if S == 8 then say(128, 96, "", 4) end
    fill1(128, 112, 64, 32, T_PANEL)
    return
  end
  if S == 8 then say(128, 96, "FLAG", 4) end   -- (with tiles of 16 its row is the three by three's; the status line names a flag under the pointer)
  local f = settileflags(cur.tile)
  for k = 0, 7 do
    layer(1)
    tile((128 + (k % 4) * 16) // S, (112 + (k // 4) * 16) // S, (f >> k) & 1 == 1 and T_BOX1 or T_BOX0)
  end
end

-- The previews, right of the drawing: the tile or sprite at its size at 128, 16; its group of four beside it (4n to 4n + 3, two by two in the
-- order a big actor takes sprites: 4n, 4n + 1 above 4n + 2, 4n + 3; for sprites, an actor of that size); with tiles, the tile three by three below
-- them, to see how they join.
local function group_x() return 128 + 2 * S end
-- (with tiles of 16 there is no FLAG label: the three by three takes its row, so that there is a row between it and the group)
local function nine_y() return S == 8 and 40 or 64 end
local function previews_h() return S == 8 and 80 or 96 end   -- the previews' height from 16

-- The tile or sprite of the group of four under the pixel x, y, if the group is there.
local function group_at(x, y)
  local x4 = group_x()
  if not keys_page and x >= x4 and x < x4 + 2 * S and y >= 16 and y < 16 + 2 * S then
    return item() - item() % 4 + ((y - 16) // S) * 2 + (x - x4) // S
  end
end

local function draw_preview()
  fill1(128, 16, 64, previews_h(), T_PANEL)
  layer(2)
  tilefill(128 // S, 16 // S, 64 // S, previews_h() // S, T_BLANK)
  local x4, g = group_x(), item() - item() % 4
  fill1(128, 16, S, S, T_CHECK)
  fill1(x4, 16, 2 * S, 2 * S, T_CHECK)
  if tab == "tile" then
    local y9 = nine_y()
    fill1(128, y9, 3 * S, 3 * S, T_CHECK)
    layer(2)
    tile(128 // S, 16 // S, cur.tile)
    for k = 0, 3 do tile(x4 // S + k % 2, 16 // S + k // 2, g + k) end
    tilefill(128 // S, y9 // S, 3, 3, cur.tile)
    actorhide(actor_id, true)
    actorhide(group_id, true)
  else
    actorhide(group_id, false)
    actortile(group_id, g)
    actorhide(actor_id, false)
    actorpos(actor_id, 128, 16)
    if tab == "anim" then
      actoranim(actor_id, anim_n, true)
    else
      actoranim(actor_id, 0)
      actortile(actor_id, cur.spr)
    end
  end
end

local MODES = {"loop", "once", "pingpong"}

local function draw_anim()
  local mode, ticks, fr = animdef(anim_n)
  if anim_sel > #fr then anim_sel = math.max(#fr, 1) end
  local per = 320 // S
  fill1(0, 160, 320, 32, T_PANEL)
  for n = 2, 3 do
    layer(n)
    tilefill(0, 160 // S, per, 32 // S, T_BLANK)
  end
  for i = 1, 32 do
    local x, y = ((i - 1) % per) * S, 160 + ((i - 1) // per) * S
    if fr[i] then
      tiledef(W_FRAMES + i - 1, sprdef(fr[i][1]))
      fill1(x, y, S, S, T_CHECK)
      layer(2)
      tile(x // S, y // S, W_FRAMES + i - 1)
      if i == anim_sel then
        layer(3)
        tile(x // S, y // S, T_FRAME)
      end
    end
  end
  say(0, 144, string.format("<T%02d> ", anim_n) .. mode:upper(), 20)
  local f = fr[anim_sel]
  say(0, 192, f and string.format("F%02d S%03d T%03d", anim_sel, f[1], f[2]) or "NO FRAMES", 12)
  say(14 * S, 192, "+ -", 3)
  say(0, 208, "+ADD -DEL [ ]TIME M", 20)
  if tab == "anim" then actoranim(actor_id, anim_n, true) end
end

local function draw_bottom()
  layer(1)
  fill1(0, 144, 320, 80, T_PANEL)
  layer(2)
  tilefill(0, 144 // S, 320 // S, 80 // S, T_BLANK)
  layer(3)
  tilefill(0, 144 // S, 320 // S, 80 // S, T_BLANK)
  if tab == "anim" then
    draw_anim()
    return
  end
  local cw = 128 // S
  layer(1)
  for cy = 0, 64 // S - 1 do
    for cx = 0, cw - 1 do tile(cx, 160 // S + cy, W_PAL + cy * cw + cx) end
  end
  draw_colours()
  draw_buttons()
end

local draw_map_screen   -- (below: the map tab's screen)

local function draw_all()
  if tab == "map" then
    draw_map_screen()
    return
  end
  layer(1)
  tilefill(0, 0, 320 // S, 240 // S, T_PANEL)
  for cy = 0, CELLS - 1 do
    for cx = 0, CELLS - 1 do tile(cx, 16 // S + cy, W_CANVAS + cy * CELLS + cx) end
  end
  layer(2)
  tilefill(0, 0, 320 // S, 240 // S, T_BLANK)
  layer(3)
  tilefill(0, 0, 320 // S, 240 // S, T_BLANK)
  load_pix()
  draw_canvas()
  draw_tabs()
  draw_sheet()
  draw_preview()
  draw_flags()
  draw_bottom()
  shown_status = nil
end

-- Where each line of KEYS goes, for the tile size.
local function place_keys()
  local rows, cols = (224 - 16) // S, (320 // S) // 20     -- 26 rows and two columns at 8 pixels, 13 and one at 16
  key_places = {}
  local col, row, i = 0, 0, 1
  while i <= #KEYS do
    local n = 1                                             -- the heading's lines
    while KEYS[i + n] and KEYS[i + n]:sub(1, 1) ~= "=" do n = n + 1 end
    if row > 0 and row + n > rows then col, row = col + 1, 0 end
    for j = i, i + n - 1 do
      key_places[j] = {col // cols + 1, (col % cols) * 20 * S, 16 + row * S}
      row = row + 1
    end
    i = i + n
  end
  key_pages = col // cols + 1
end

-- The keys tab: its page, in place of everything below the tabs.
local function draw_keys()
  layer(1)
  tilefill(0, 1, 320 // S, 240 // S - 1, T_PANEL)
  for n = 2, 3 do
    layer(n)
    tilefill(0, 1, 320 // S, 240 // S - 1, T_BLANK)
  end
  actorhide(actor_id, true)
  actorhide(group_id, true)
  for j, line in ipairs(KEYS) do
    local p = key_places[j]
    if p[1] == keys_page then
      if line:sub(1, 1) == "=" then
        fill1(p[2], p[3], 19 * S, S, T_SEL)
        line = line:sub(2)
      end
      say(p[2], p[3], line)
    end
  end
  shown_status = nil
end

local function keys_turn(d)
  local p = (keys_page - 1 + d) % key_pages + 1
  if p ~= keys_page then
    keys_page = p
    draw_keys()
  end
end

-- Something about the item changed: what shows it besides the drawing.
local function shown_changed()
  if tab ~= "tile" then
    sheet_copy(cur.spr)
    if tab == "anim" then draw_anim() end
  end
  draw_tabs()
end

local function commit()
  local s = string.char(table.unpack(pix))
  if kind() == "tile" then tiledef(cur.tile, s) else sprdef(cur.spr, s) end
  dirty = true
  shown_changed()
end

-- ---- undo ----

local function snapshot()
  return {k = kind(), n = item(), s = item_string()}
end

local function remember(step)
  undo[#undo + 1] = step
  if #undo > 100 then table.remove(undo, 1) end
  redo = {}
  dirty = true
end

-- Puts a step back; returns the step that undoes that.
local function swap(step)
  if step.k == "tile" then
    local now = tiledef(step.n)
    tiledef(step.n, step.s)
    return {k = "tile", n = step.n, s = now}
  elseif step.k == "spr" then
    local now = sprdef(step.n)
    sprdef(step.n, step.s)
    return {k = "spr", n = step.n, s = now}
  elseif step.k == "pal" then
    local r, g, b = palette(step.i)
    palette(step.i, step.r, step.g, step.b)
    return {k = "pal", i = step.i, r = r, g = g, b = b}
  elseif step.k == "flag" then
    local f = settileflags(step.n)
    settileflags(step.n, step.f)
    return {k = "flag", n = step.n, f = f}
  else
    local m, t, fr = animdef(step.n)
    animdef(step.n, step.m, step.t, step.fr)
    return {k = "anim", n = step.n, m = m, t = t, fr = fr}
  end
end

local function undo_redo(from, to, what)
  local step = table.remove(from)
  if not step then
    status("NOTHING TO " .. what)
    return
  end
  to[#to + 1] = swap(step)
  dirty = true
  draw_all()
end

-- ---- drawing tools ----

local function set_px(x, y, c)
  if x < 0 or y < 0 or x >= S or y >= S then return end
  local i = y * S + x + 1
  if pix[i] ~= c then
    pix[i] = c
    draw_pixel(x, y)
  end
end

local function line(x0, y0, x1, y1, c, put)
  local n = math.max(math.abs(x1 - x0), math.abs(y1 - y0))
  for i = 0, n do
    local x = n > 0 and x0 + math.floor((x1 - x0) * i / n + 0.5) or x0
    local y = n > 0 and y0 + math.floor((y1 - y0) * i / n + 0.5) or y0
    put(x, y, c)
  end
end

local function rect(x0, y0, x1, y1, c, filled, put)
  if x0 > x1 then x0, x1 = x1, x0 end
  if y0 > y1 then y0, y1 = y1, y0 end
  for y = y0, y1 do
    for x = x0, x1 do
      if filled or x == x0 or x == x1 or y == y0 or y == y1 then put(x, y, c) end
    end
  end
end

local function shape(x0, y0, x1, y1, c, put)
  if tool == "L" then line(x0, y0, x1, y1, c, put) else rect(x0, y0, x1, y1, c, tool == "B", put) end
end

local function flood(x, y, c)
  local from = pix[y * S + x + 1]
  if from == c then return end
  local stack = {x, y}
  while #stack > 0 do
    local py = table.remove(stack)
    local px = table.remove(stack)
    local i = py * S + px + 1
    if px >= 0 and py >= 0 and px < S and py < S and pix[i] == from then
      pix[i] = c
      stack[#stack + 1] = px + 1; stack[#stack + 1] = py
      stack[#stack + 1] = px - 1; stack[#stack + 1] = py
      stack[#stack + 1] = px; stack[#stack + 1] = py + 1
      stack[#stack + 1] = px; stack[#stack + 1] = py - 1
    end
  end
end

local function put_over(x, y, c)
  if x >= 0 and y >= 0 and x < S and y < S then over[y * S + x + 1] = c end
end

local function put_pix(x, y, c)
  if x >= 0 and y >= 0 and x < S and y < S then pix[y * S + x + 1] = c end
end

-- The pixel of the drawing under the pointer (kept inside the drawing).
local function canvas_xy()
  local x, y = mx // Z, (my - 16) // Z
  return math.max(0, math.min(S - 1, x)), math.max(0, math.min(S - 1, y))
end

local function in_canvas(x, y) return x >= 0 and x < 128 and y >= 16 and y < 144 end

local function stroke_end()
  if not stroke then return end
  if tool == "P" then
    commit()
    remember(stroke.step)
  else
    local x, y = canvas_xy()
    over = {}
    shape(stroke.ax, stroke.ay, x, y, stroke.c, put_pix)
    draw_canvas()
    commit()
    remember(stroke.step)
  end
  stroke = nil
end

local function stroke_move()
  if not stroke then return end
  local x, y = canvas_xy()
  if tool == "P" then
    if x ~= stroke.x or y ~= stroke.y then
      line(stroke.x, stroke.y, x, y, stroke.c, set_px)
      stroke.x, stroke.y = x, y
      commit()
    end
  elseif x ~= stroke.x or y ~= stroke.y then
    stroke.x, stroke.y = x, y
    over = {}
    shape(stroke.ax, stroke.ay, x, y, stroke.c, put_over)
    draw_canvas()
  end
end

-- A button went down on the drawing (from the keys: `keys` is true, and it comes up again at once).
local function canvas_press(btn, keys)
  stroke_end()                         -- (the other button's, if it is still down: it is one step to undo, this another)
  local x, y = canvas_xy()
  local c = btn == 1 and A or B
  if tool == "K" then
    if btn == 1 then A = pix[y * S + x + 1] else B = pix[y * S + x + 1] end
    draw_colours()
  elseif tool == "F" then
    local step = snapshot()
    flood(x, y, c)
    draw_canvas()
    commit()
    remember(step)
  elseif tool == "P" then
    stroke = {btn = btn, c = c, step = snapshot(), x = x, y = y}
    set_px(x, y, c)
    commit()
    if keys then stroke_end() end
  elseif keys then
    if pending then
      stroke = {btn = btn, c = pending.c, step = snapshot(), ax = pending.x, ay = pending.y, x = x, y = y}
      pending = nil
      stroke_end()
    else
      pending = {x = x, y = y, c = c}
      over = {}
      put_over(x, y, c)
      draw_canvas()
      status("SPACE AT OTHER END")
    end
  else
    stroke = {btn = btn, c = c, step = snapshot(), ax = x, ay = y, x = x, y = y}
    over = {}
    shape(x, y, x, y, c, put_over)
    draw_canvas()
  end
end

-- ---- what the whole item does ----

local function transform(f)
  local step = snapshot()
  local old = {table.unpack(pix)}
  for y = 0, S - 1 do
    for x = 0, S - 1 do
      local sx, sy = f(x, y)
      pix[y * S + x + 1] = old[sy * S + sx + 1]
    end
  end
  draw_canvas()
  commit()
  remember(step)
end

local function replace(s)
  local step = snapshot()
  for i = 1, S * S do pix[i] = s:byte(i) end
  draw_canvas()
  commit()
  remember(step)
end

local function select_item(n)
  n = n % 256
  cur[kind()] = n
  local row = n // SHEETC
  if row < top[kind()] or row >= top[kind()] + SHEETC then
    top[kind()] = math.min(row, 256 // SHEETC - SHEETC)
    draw_sheet()
  else
    draw_selection()
  end
  load_pix()
  pending, stroke = nil, nil
  draw_canvas()
  draw_tabs()
  draw_flags()
  draw_preview()
end

local function scroll_sheet(d)
  local t = math.max(0, math.min(256 // SHEETC - SHEETC, top[kind()] + d))
  if t ~= top[kind()] then
    top[kind()] = t
    draw_sheet()
  end
end

-- The background (U): what the see-through pixels show.
local function set_back(d)
  back = (back - 1 + d) % #BACKS + 1
  tiledef(T_CHECK, checker())
  tiledef(T_GRID, grid_tile())
  draw_canvas()
  if tab ~= "anim" and tab ~= "map" then draw_colours() end   -- (a see-through A or B; the animation tables have the row instead)
  status("BACK: " .. BACKS[back][1])
end

local mp = {}   -- the map's functions that the rest uses (the map's own are local to the function below: a function has a limit of 200 locals)
local function map_code()
-- ---- the map (F4) ----
-- Its layers are kept as readmap gives them. The view (192 pixels square below the tabs) shows the part of the layer being drawn that is on the
-- screen: its entries on the editor's layer 2, over the layer behind it (or the checks, or the dark of outside the layer) on layer 1, with the grid
-- on layer 3. Tile A is the tile the other tabs draw (cur.tile).

local MAP_MOST = 65536             -- the most tiles in a layer the editor makes (it holds them in a Lua table)
local MAP_UNDO = 30                -- steps kept (a step can hold a whole layer)
local MAP_BUTTONS = {{"P", "F", "L", "R"}, {"B", "K", "C", "V"}, {"1", "2", "3", "4"}, {"G", "O", "M", "N"}}   -- (X and Y: beside tile A, below)
local MAP_HINTS = {P = "PEN", F = "FILL", L = "LINE", R = "RECTANGLE", B = "BOX", K = "PICK A TILE UP", C = "COPY, RIGHT: CUT", V = "PASTE THE COPY",
                   X = "FLIP A ACROSS", Y = "FLIP A UP/DOWN", G = "GRID", O = "THE LAYER BEHIND", M = "THE LAYER WRAPS", N = "THE LAYER SIZE"}

-- Copying and pasting: the copy (C) is {w =, h =, and its w * h entries}; while it is being taken, the cells from one corner to the other are
-- marked (msel: x0, y0, x1, y1); with V the view shows it where it would go, its top left at mpaste (x, y), the cell under the pointer.
local mclip, msel, mpaste

local function new_layer(w, h, wrap)
  local t = {w = w, h = h, wrap = wrap or false}
  for i = 1, w * h do t[i] = 0 end
  return t
end

local function map_layer() return map.layers[lay] end

local function first_layer()
  for n = 1, 4 do
    if map.layers[n] then return n end
  end
end

local function entry_at(L, x, y)   -- nil outside the layer
  if L and x >= 0 and y >= 0 and x < L.w and y < L.h then return L[y * L.w + x + 1] end
end

local function behind_layer()      -- the nearest layer under the one being drawn, if it is shown
  if behind then
    for n = lay - 1, 1, -1 do
      if map.layers[n] then return map.layers[n] end
    end
  end
end

local function put_entry(cx, cy, e) tile(cx, cy, e & 1023, (e >> 10) & 3) end

local function in_view(x, y) return x >= 0 and x < 192 and y >= 16 and y < 208 end

-- The layer's cell under the pointer (kept inside the view).
local function view_cell()
  return vx + math.max(0, math.min(VW - 1, mx // S)), vy + math.max(0, math.min(VH - 1, (my - 16) // S))
end

local blank0                       -- tile 0 is all see-through (as it is in most games: the empty tile), so the checks show where the layer behind has it

local function pasted_at(x, y)     -- what the copy being pasted puts at the layer's x, y, if it reaches there
  local p, c = mpaste, mclip
  if p and x >= p.x and y >= p.y and x < p.x + c.w and y < p.y + c.h then return c[(y - p.y) * c.w + x - p.x + 1] end
end

local function marked(x, y)
  local s = msel
  return (s and x >= s[1] and y >= s[2] and x <= s[3] and y <= s[4]) or pasted_at(x, y) ~= nil
end

-- The view's cell cx, cy, from L (the layer being drawn) and B (the one behind, or nil).
local function draw_map_cell(cx, cy, L, B)
  local x, y, sy = vx + cx, vy + cy, 16 // S + cy
  local e = entry_at(L, x, y)
  layer(1)
  if not e then
    tile(cx, sy, T_OUT)
  else
    local b = entry_at(B, x, y)
    if b and (b & 1023 ~= 0 or not blank0) then put_entry(cx, sy, b) else tile(cx, sy, T_CHECK) end
  end
  layer(2)
  if e then put_entry(cx, sy, pasted_at(x, y) or map_over[y * L.w + x + 1] or e) else tile(cx, sy, T_BLANK) end
  layer(3)
  tile(cx, sy, marked(x, y) and T_MARK or grid and T_GRID or T_BLANK)
end

local function paste_cell()        -- where the copy would be pasted (V, the pointer on the view), or nil
  if tool == "V" and mclip and in_view(mx, my) then return view_cell() end
end

local function draw_map_view()
  local L, B = map_layer(), behind_layer()
  blank0 = tiledef(0) == string.rep("\0", S * S)
  local px, py = paste_cell()
  mpaste = px and {x = px, y = py}
  for cy = 0, VH - 1 do
    for cx = 0, VW - 1 do draw_map_cell(cx, cy, L, B) end
  end
end

local function map_cell_changed(x, y)
  if x >= vx and y >= vy and x < vx + VW and y < vy + VH then draw_map_cell(x - vx, y - vy, map_layer(), behind_layer()) end
end

local function draw_map_buttons()
  local on = {[tool] = true, G = grid, O = behind, M = map_layer().wrap, [tostring(lay)] = true}
  for r, row in ipairs(MAP_BUTTONS) do
    for c, k in ipairs(row) do
      local t = T_PANEL
      if on[k] then t = T_SEL elseif tonumber(k) and map.layers[tonumber(k)] then t = T_OUT end   -- (the layers there are, on grey)
      fill1(192 + (c - 1) * 2 * S, 144 + (r - 1) * 16, S, S, t)
    end
    say(192, 144 + (r - 1) * 16, table.concat(row, " "), 128 // S)
  end
end

-- Below the view: tiles A (as it is put down) and B, the buttons X and Y that flip A, then the layer's size, and (with tiles of 8) the layer
-- and the map's file.
local function draw_map_info()
  fill1(0, 208, 320, 16, T_PANEL)
  layer(2)
  tilefill(0, 208 // S, 320 // S, 16 // S, T_BLANK)
  fill1(0, 208, 2 * S, S, T_CHECK)
  for f = 1, 2 do
    if mflip & f == f then fill1((2 * f + 1) * S, 208, S, S, T_SEL) end
  end
  layer(2)
  put_entry(0, 208 // S, cur.tile | (mflip << 10))
  tile(1, 208 // S, mapB)
  local L = map_layer()
  local s = string.format("%dX%d", L.w, L.h) .. (L.wrap and " WRAPS" or "")
  if S == 8 then s = string.format("L%d ", lay) .. s .. "  " .. map.name end
  say(3 * S, 208, "X Y " .. s, 320 // S - 3)
end

draw_map_screen = function()
  layer(1)
  tilefill(0, 0, 320 // S, 240 // S, T_PANEL)
  for n = 2, 3 do
    layer(n)
    tilefill(0, 0, 320 // S, 240 // S, T_BLANK)
  end
  actorhide(actor_id, true)
  actorhide(group_id, true)
  draw_tabs()
  draw_sheet()
  draw_map_view()
  draw_map_buttons()
  draw_map_info()
  shown_status = nil
end

local function map_clamp_view()
  local L = map_layer()
  vx = math.max(0, math.min(vx, L.w - VW))
  vy = math.max(0, math.min(vy, L.h - VH))
end

local map_stroke_move   -- (below)

local function map_scroll(dx, dy)
  local ox, oy = vx, vy
  vx, vy = vx + dx, vy + dy
  map_clamp_view()
  if vx ~= ox or vy ~= oy then
    draw_map_view()
    map_stroke_move()   -- (the pointer is over another cell now)
  end
end

local function map_remember(step)
  map_undo[#map_undo + 1] = step
  if #map_undo > MAP_UNDO then table.remove(map_undo, 1) end
  map_redo = {}
  if not map_dirty then
    map_dirty = true
    draw_tabs()
  end
end

-- Tile A (and its flips, if given), and B.
local function map_set_a(n, f)
  cur.tile = n % 256
  if f then mflip = f end
  local row = cur.tile // SHEETC
  if row < top.tile or row >= top.tile + SHEETC then
    top.tile = math.min(row, 256 // SHEETC - SHEETC)
    draw_sheet()
  else
    draw_selection()
  end
  draw_tabs()
  draw_map_buttons()
  draw_map_info()
end

local function map_set_b(n)
  mapB = n % 256
  draw_selection()
  draw_map_info()
end

-- ---- the map's tools ----

local put_cells   -- the step map_put keeps what it changes in: {[index] = what was there}

local function map_put(x, y, e)
  local L = map_layer()
  if entry_at(L, x, y) then
    local i = y * L.w + x + 1
    if L[i] ~= e then
      if put_cells[i] == nil then put_cells[i] = L[i] end
      L[i] = e
      map_cell_changed(x, y)
    end
  end
end

local function over_put(x, y, e)
  local L = map_layer()
  if entry_at(L, x, y) then map_over[y * L.w + x + 1] = e end
end

-- F: the cells joined to x, y that are as it is, all made e. Each is filled as it is listed (so that none is listed twice: the list stays short, 992
-- cells at most for an empty layer of 64 x 32, where listing every neighbour and looking at it later lists 4726, 128 KB of Lua's memory).
local function map_flood(x, y, e)
  local L = map_layer()
  local from = entry_at(L, x, y)
  if from == nil or from == e then return end
  local stack = {}
  local function visit(px, py)
    if entry_at(L, px, py) == from then
      map_put(px, py, e)
      stack[#stack + 1] = px
      stack[#stack + 1] = py
    end
  end
  visit(x, y)
  while #stack > 0 do
    local py = table.remove(stack)
    local px = table.remove(stack)
    visit(px + 1, py)
    visit(px - 1, py)
    visit(px, py + 1)
    visit(px, py - 1)
  end
end

-- ---- copying and pasting ----

local function set_sel(ax, ay, x, y)
  msel = {math.min(ax, x), math.min(ay, y), math.max(ax, x), math.max(ay, y)}
end

-- C: the cells marked (those in the layer), as the copy; the right button (btn 2) cuts them, tile B in their place (`step`, a step to undo).
-- V is the tool then, the copy where the pointer is.
local function map_copy(btn, step)
  local L, s = map_layer(), msel
  local x0, y0, x1, y1 = math.max(0, s[1]), math.max(0, s[2]), math.min(L.w - 1, s[3]), math.min(L.h - 1, s[4])
  msel = nil
  if x0 > x1 or y0 > y1 then
    draw_map_view()
    status("NOTHING THERE TO COPY")
    return
  end
  local c = {w = x1 - x0 + 1, h = y1 - y0 + 1}
  for y = y0, y1 do
    for x = x0, x1 do c[#c + 1] = L[y * L.w + x + 1] end
  end
  mclip = c
  if btn == 2 then
    put_cells = step.cells
    for y = y0, y1 do
      for x = x0, x1 do map_put(x, y, mapB) end
    end
    if next(step.cells) then map_remember(step) end
  end
  tool = "V"
  draw_map_view()
  draw_map_buttons()
  status(string.format("%s %dX%d", btn == 2 and "CUT" or "COPIED", c.w, c.h), 3)
end

-- V: the copy with its top left at x, y (what is outside the layer left out); the right button leaves the cells under its tile 0s as they are.
local function map_paste(btn, x, y)
  local c, step = mclip, {lay = lay, cells = {}}
  put_cells = step.cells
  for j = 0, c.h - 1 do
    for i = 0, c.w - 1 do
      local e = c[j * c.w + i + 1]
      if btn == 1 or e & 1023 ~= 0 then map_put(x + i, y + j, e) end
    end
  end
  if next(step.cells) then map_remember(step) end
end

-- X or Y with V: the copy flipped (f: 1 across, 2 up and down), each entry with it; a blank tile 0 stays as it is, flipping it would change
-- nothing but its number (and a game may look for 0).
local function flip_copy(f)
  local c = mclip
  local t = {w = c.w, h = c.h}
  for j = 0, c.h - 1 do
    for i = 0, c.w - 1 do
      local si, sj = f == 1 and c.w - 1 - i or i, f == 2 and c.h - 1 - j or j
      local e = c[sj * c.w + si + 1]
      if e & 1023 ~= 0 or not blank0 then e = e ~ (f << 10) end
      t[j * c.w + i + 1] = e
    end
  end
  mclip = t
  draw_map_view()
end

-- With V, the copy follows the pointer: the view drawn again when the cell it would go to changes (or it comes or goes).
local function paste_follow()
  local x, y = paste_cell()
  local p = mpaste
  if x ~= (p and p.x) or y ~= (p and p.y) then draw_map_view() end
end

local function map_stroke_end()
  local s = mstroke
  if not s then return end
  mstroke = nil
  if s.sel then
    map_copy(s.btn, s.step)
    return
  end
  put_cells = s.step.cells
  if s.ax then
    map_over = {}
    shape(s.ax, s.ay, s.x, s.y, s.e, map_put)
    draw_map_view()
  end
  if next(s.step.cells) then map_remember(s.step) end
end

-- The pointer moved (or the view under it): a stroke goes on, the cells being copied (C from the keys too) are marked to it, the copy follows it.
map_stroke_move = function()
  if keys_page then return end      -- (the keys are on the screen, not the map)
  local s = mstroke or (mpending and mpending.sel and mpending)
  if not s then
    paste_follow()
    return
  end
  local x, y = view_cell()
  if x == s.x and y == s.y then return end
  if s.sel then
    s.x, s.y = x, y
    set_sel(s.ax, s.ay, x, y)
    draw_map_view()
  elseif s.ax then
    s.x, s.y = x, y
    map_over = {}
    shape(s.ax, s.ay, x, y, s.e, over_put)
    draw_map_view()
  else
    put_cells = s.step.cells
    line(s.x, s.y, x, y, s.e, map_put)
    s.x, s.y = x, y
  end
end

-- What the map is doing ends: a stroke, a line or box from the keys, cells being copied from the keys (not copied).
local function map_stop()
  map_stroke_end()
  if mpending then
    mpending, map_over, msel = nil, {}, nil
    draw_map_view()
  end
end

-- A button went down on the view (from the keys: `keys` is true, and it comes up again at once).
local function map_press(btn, keys)
  map_stroke_end()
  local x, y = view_cell()
  if tool == "K" then
    local e = entry_at(map_layer(), x, y)
    if e and btn == 1 then map_set_a(e & 1023, e >> 10) elseif e then map_set_b(e & 1023) end
    return
  elseif tool == "V" then
    map_paste(btn, x, y)
    return
  end
  local e = btn == 1 and (cur.tile | (mflip << 10)) or mapB
  local step = {lay = lay, cells = {}}
  put_cells = step.cells
  if tool == "F" then
    map_flood(x, y, e)
    if next(step.cells) then map_remember(step) end
  elseif tool == "P" then
    mstroke = {btn = btn, e = e, step = step, x = x, y = y}
    map_put(x, y, e)
    if keys then map_stroke_end() end
  elseif keys then
    local p = mpending
    if p then                        -- (the button the first end was given with: what C does)
      mstroke = {btn = p.btn, e = p.e, step = step, ax = p.ax, ay = p.ay, x = x, y = y, sel = p.sel}
      mpending = nil
      map_stroke_end()
    else
      mpending = {btn = btn, e = e, ax = x, ay = y, x = x, y = y, sel = tool == "C"}
      map_over = {}
      if tool == "C" then set_sel(x, y, x, y) else over_put(x, y, e) end
      draw_map_view()
      status("SPACE AT OTHER END")
    end
  else
    mstroke = {btn = btn, e = e, step = step, ax = x, ay = y, x = x, y = y, sel = tool == "C"}
    map_over = {}
    if tool == "C" then set_sel(x, y, x, y) else over_put(x, y, e) end
    draw_map_view()
  end
end

local function map_pick()          -- the middle button: tile A, as it is there
  local x, y = view_cell()
  local e = entry_at(map_layer(), x, y)
  if e then map_set_a(e & 1023, e >> 10) end
end

-- ---- the map's undo, and its layers ----

-- Puts a step back; returns the step that undoes that. A step is some cells of a layer, a layer's wrapping, or a whole layer (false: none).
local function map_swap(step)
  if step.cells then
    local L, back = map.layers[step.lay], {}
    for i, old in pairs(step.cells) do
      back[i] = L[i]
      L[i] = old
    end
    return {lay = step.lay, cells = back}
  elseif step.wrap ~= nil then
    local L = map.layers[step.lay]
    local was = L.wrap
    L.wrap = step.wrap
    return {lay = step.lay, wrap = was}
  end
  local now = map.layers[step.lay] or false
  map.layers[step.lay] = step.whole or nil
  return {lay = step.lay, whole = now}
end

local function map_undo_redo(from, to, what)
  map_stop()
  local step = table.remove(from)
  if not step then
    status("NOTHING TO " .. what)
    return
  end
  to[#to + 1] = map_swap(step)
  lay = map.layers[step.lay] and step.lay or first_layer()   -- (the layer it changed)
  map_clamp_view()
  map_dirty = true
  draw_map_screen()
end

local function map_layer_key(n)
  map_stop()
  if map.layers[n] then
    lay = n
    map_clamp_view()
    draw_map_view()
    draw_map_buttons()
    draw_map_info()
    return
  end
  confirm(string.format("NEW LAYER %d? Y N", n), function()
    local L = map_layer()
    map.layers[n] = new_layer(L.w, L.h)
    map_remember({lay = n, whole = false})
    lay = n
    draw_map_view()
    draw_map_buttons()
    draw_map_info()
    status(string.format("NEW LAYER %dX%d", L.w, L.h), 3)
  end)
end

local function map_wrap()
  local L = map_layer()
  map_remember({lay = lay, wrap = L.wrap})
  L.wrap = not L.wrap
  draw_map_buttons()
  draw_map_info()
end

local function map_clear()
  map_stop()
  confirm(string.format("CLEAR LAYER %d? Y N", lay), function()
    local L = map_layer()
    map_remember({lay = lay, whole = L})
    map.layers[lay] = new_layer(L.w, L.h, L.wrap)
    draw_map_view()
  end)
end

-- N: the layer's size, typed as 64X32 (what fits of it is kept); 0 takes the layer away, if there is another.
local function map_size(text)
  local L = map_layer()
  if text:match("^%s*0%s*$") then
    local other
    for n = 1, 4 do
      if n ~= lay and map.layers[n] and not other then other = n end
    end
    if not other then
      status("THE ONLY LAYER STAYS", 3)
      return
    end
    map_remember({lay = lay, whole = L})
    map.layers[lay] = nil
    lay = other
    map_clamp_view()
    draw_map_screen()
    return
  end
  local w, h = text:match("^%s*(%d+)%s*[xX%*]%s*(%d+)%s*$")
  w, h = tonumber(w), tonumber(h)
  if not w or w < 1 or h < 1 then
    status("TYPE A SIZE: 64X32", 3)
    return
  end
  if w * h > MAP_MOST then
    status(string.format("%d TILES AT MOST", MAP_MOST), 3)
    return
  end
  if w == L.w and h == L.h then return end
  local t = new_layer(w, h, L.wrap)
  for y = 0, math.min(h, L.h) - 1 do
    for x = 0, math.min(w, L.w) - 1 do t[y * w + x + 1] = L[y * L.w + x + 1] end
  end
  map_remember({lay = lay, whole = L})
  map.layers[lay] = t
  map_clamp_view()
  draw_map_view()
  draw_map_buttons()
  draw_map_info()
end

-- ---- the map's file ----

local function default_map_name()  -- the graphics file's name with .MAP (.map if it is in small letters)
  local base, ext = file:match("^(.*)%.(%w+)$")
  if base then return base .. "." .. (ext == ext:lower() and "map" or "MAP") end
  return file .. ".MAP"
end

-- The map in the file `name`, or a new one of that name if there is no such file. False (and the map as it was) if the file is no map.
local function open_map(name)
  local f = io.open(name, "r")
  if f then
    f:close()
    local ok, m, size = pcall(readmap, name)
    if not ok then
      status("NOT A MAP: SEE TEXT", 4)
      print(m)
      return false
    end
    if not next(m) then
      status("NO MAP IN " .. name, 4)
      return false
    end
    map = {name = name, layers = m}
    if size ~= S then status(string.format("ITS TILES: %d PIXELS", size), 4) end
  else
    map = {name = name, layers = {[1] = new_layer(512 // S, 256 // S)}}
    status("NEW MAP " .. name, 3)
  end
  map_dirty, map_undo, map_redo, map_over, mstroke, mpending = false, {}, {}, {}, nil, nil
  lay, vx, vy = first_layer(), 0, 0
  return true
end

local function ensure_map()
  if map or open_map(default_map_name()) then return end
  for i = 1, 99 do                   -- (a file of that name that is no map: a new map, under a name no file has, so that saving it loses nothing)
    local name = "NEW" .. i .. ".MAP"
    local f = io.open(name, "r")
    if not f then
      open_map(name)
      return
    end
    f:close()
  end
end

local function save_map()
  local ok, err = pcall(writemap, map.name, map.layers)
  if ok then
    map_dirty = false
  else
    status("MAP NOT SAVED", 4)
    print(err)
  end
  return ok
end


-- Ctrl+O on the map: another map, its name typed.
local function ask_map()
  prompt("MAP: ", map.name, function(name)
    if name ~= "" and open_map(name) then draw_map_screen() end
  end)
end

-- A key on the map; false for those it leaves to on_key (the pointer, its buttons, the tabs, saving and leaving).
local function map_key(k)
  if k == "up" or k == "down" or k == "left" or k == "right" or k == " " or k == "enter" or k == "escape" or k == "ctrl+s" or k == "tab"
     or k:match("^f%d+$") then
    return false
  end
  local u = #k == 1 and k:upper()
  if k == "ctrl+o" then
    map_stop()
    if map_dirty then
      confirm("SAVE MAP FIRST? Y N", function() if save_map() then draw_tabs() ask_map() end end, ask_map)
    else
      ask_map()
    end
  elseif k == "ctrl+z" or k == "z" then map_undo_redo(map_undo, map_redo, "UNDO")
  elseif k == "ctrl+y" or k == "Z" then map_undo_redo(map_redo, map_undo, "REDO")
  elseif k == "home" then map_scroll(-vx, -vy)
  elseif k == "w" or k == "W" then map_scroll(0, k == "W" and -VH or -1)
  elseif k == "s" or k == "S" then map_scroll(0, k == "S" and VH or 1)
  elseif k == "a" or k == "A" then map_scroll(k == "A" and -VW or -1, 0)
  elseif k == "d" or k == "D" then map_scroll(k == "D" and VW or 1, 0)
  elseif (u == "X" or u == "Y") and tool == "V" then flip_copy(u == "X" and 1 or 2)
  elseif u == "X" or u == "Y" then
    mflip = mflip ~ (u == "X" and 1 or 2)
    draw_map_info()
  elseif u == "G" then
    grid = not grid
    draw_map_view()
    draw_map_buttons()
  elseif u == "O" then
    behind = not behind
    draw_map_view()
    draw_map_buttons()
  elseif u == "M" then map_wrap()
  elseif u == "N" then
    map_stop()
    local L = map_layer()
    prompt("SIZE: ", string.format("%dX%d", L.w, L.h), map_size)
  elseif k == "delete" then map_clear()
  elseif k == "u" then set_back(1)
  elseif k == "U" then set_back(-1)
  elseif k == "," or k == "pageup" then map_set_a(cur.tile - 1)
  elseif k == "." or k == "pagedown" then map_set_a(cur.tile + 1)
  elseif k == "[" then map_set_b(mapB - 1)
  elseif k == "]" then map_set_b(mapB + 1)
  elseif #k == 1 and k >= "1" and k <= "4" then map_layer_key(k:byte() - 48)
  elseif u == "V" and not mclip then status("NOTHING COPIED YET: C")
  elseif u == "P" or u == "F" or u == "L" or u == "R" or u == "B" or u == "K" or u == "C" or u == "V" then
    map_stop()
    tool = u
    draw_map_buttons()
    paste_follow()
  end
  return true
end

local function info_button(x, y)   -- X or Y below the view, if one is at x, y
  if y >= 208 and y < 208 + S then return ({[3] = "X", [5] = "Y"})[x // S] end
end

-- A click on the map's screen: the view, the sheet (left: tile A, right: tile B), the buttons.
local function map_click(btn, keys, x, y)
  if in_view(x, y) then
    map_press(btn, keys)
  elseif x >= 192 and y >= 16 and y < 144 then
    local n = (top.tile + (y - 16) // S) * SHEETC + (x - 192) // S
    if btn == 1 then map_set_a(n) else map_set_b(n) end
  elseif x >= 192 and y >= 144 and y < 208 then
    local c, r = (x - 192) // S, (y - 144) // 16 + 1
    local k = c % 2 == 0 and MAP_BUTTONS[r][c // 2 + 1]
    if k then map_key(k:lower()) end
  elseif info_button(x, y) then
    map_key(info_button(x, y):lower())
  end
end

local function map_hover(x, y)
  if in_view(x, y) then
    local cx, cy = view_cell()
    local e = entry_at(map_layer(), cx, cy)
    if not e then return string.format("%03d,%03d OUTSIDE", cx, cy) end
    return string.format("%03d,%03d T%03d", cx, cy, e & 1023) .. ({"", " X", " Y", " XY"})[(e >> 10) + 1]
  elseif x >= 192 and y >= 16 and y < 144 then
    return string.format("TILE %03d", (top.tile + (y - 16) // S) * SHEETC + (x - 192) // S)
  elseif x >= 192 and y >= 144 and y < 208 then
    local c, r = (x - 192) // S, (y - 144) // 16 + 1
    local k = c % 2 == 0 and MAP_BUTTONS[r][c // 2 + 1]
    local n = k and tonumber(k)
    if n then
      local L = map.layers[n]
      return L and string.format("LAYER %d %dX%d", n, L.w, L.h) or string.format("LAYER %d: NONE", n)
    elseif k then
      return k .. " " .. MAP_HINTS[k]
    end
  elseif y >= 208 and y < 208 + S and x < 2 * S then
    return x < S and string.format("A: TILE %03d", cur.tile) or string.format("B: TILE %03d", mapB)
  elseif info_button(x, y) then
    local k = info_button(x, y)
    return k .. " " .. (tool == "V" and ({X = "FLIP COPY ACROSS", Y = "FLIP COPY UP/DOWN"})[k] or MAP_HINTS[k])
  end
  return map.name .. (map_dirty and " *" or "")
end


mp.stop, mp.ensure, mp.save, mp.key, mp.click, mp.hover = map_stop, ensure_map, save_map, map_key, map_click, map_hover
mp.stroke_move, mp.stroke_end, mp.pick, mp.in_view, mp.scroll = map_stroke_move, map_stroke_end, map_pick, in_view, map_scroll
end
map_code()

local rgb_close   -- (below)

-- Whatever is going on ends: a stroke, a line from the keys, the colour editor (a step to undo, if it changed the colour), the map's drawing.
local function stop_doing()
  stroke_end()
  if pending then
    pending, over = nil, {}
    draw_canvas()
  end
  if rgb_edit then rgb_close() end
  if map then mp.stop() end
end

local function set_tab(t)
  if t == tab and not keys_page then return end
  stop_doing()
  if t == "map" then mp.ensure() elseif tool == "C" or tool == "V" then tool = "P" end   -- (the map's own tools)
  local all = keys_page or tab == "tile" or t == "tile" or tab == "map" or t == "map"
  tab, keys_page = t, nil
  if all then
    draw_all()
  else
    draw_tabs()
    draw_preview()
    draw_bottom()
  end
end

local function show_keys()
  stop_doing()
  keys_page = 1
  draw_tabs()
  draw_keys()
end

local function choose_colour(btn, c)
  if rgb_edit then rgb_close() end
  c = c % 256
  if btn == 1 then A = c else B = c end
  draw_colours()
end

local function toggle_flag(k)
  if tab ~= "tile" then return end
  local f = settileflags(cur.tile)
  remember({k = "flag", n = cur.tile, f = f})
  settileflags(cur.tile, f ~ (1 << k))
  draw_flags()
  draw_tabs()
end

-- ---- colour A's red, green and blue ----

local function rgb_change(d)
  local v = {palette(A)}
  v[chan] = math.max(0, math.min(255, v[chan] + d))
  palette(A, v[1], v[2], v[3])
  dirty = true
  draw_colours()
  draw_tabs()
end

local function rgb_open()
  if tab == "anim" or tab == "map" then return end
  rgb_edit = true
  rgb_before = {palette(A)}
  rgb_before.i = A
  chan = 1
  draw_colours()
  status("ARROWS, ENTER: DONE", 4)
end

rgb_close = function()
  rgb_edit = false
  local r, g, b = palette(rgb_before.i)
  if r ~= rgb_before[1] or g ~= rgb_before[2] or b ~= rgb_before[3] then
    remember({k = "pal", i = rgb_before.i, r = rgb_before[1], g = rgb_before[2], b = rgb_before[3]})
  end
  draw_colours()
end

-- ---- animation tables ----

-- f(mode, frames) changes the frames (a copy) and returns the new mode, if it changes it.
local function anim_change(f)
  local mode, ticks, fr = animdef(anim_n)
  local _, _, before = animdef(anim_n)
  local m2 = f(mode, fr)
  remember({k = "anim", n = anim_n, m = mode, t = ticks, fr = before})
  animdef(anim_n, m2 or mode, ticks, fr)
  draw_anim()
  draw_tabs()
end

local function anim_add()
  local _, _, fr = animdef(anim_n)
  if #fr >= 32 then
    status("32 FRAMES AT MOST")
    return
  end
  anim_change(function(mode, fr)
    table.insert(fr, math.min(anim_sel + 1, #fr + 1), {cur.spr, 8})
    anim_sel = math.min(anim_sel + 1, #fr)
    if #fr == 1 then anim_sel = 1 end
  end)
end

local function anim_del()
  anim_change(function(mode, fr)
    if fr[anim_sel] then table.remove(fr, anim_sel) end
  end)
end

local function anim_ticks(d)
  anim_change(function(mode, fr)
    local f = fr[anim_sel]
    if f then f[2] = math.max(1, math.min(255, f[2] + d)) end
  end)
end

local function anim_mode()
  anim_change(function(mode, fr)
    for i, m in ipairs(MODES) do
      if m == mode then return MODES[i % 3 + 1] end
    end
  end)
end

local function anim_table(d)
  anim_n = (anim_n - 1 + d) % 32 + 1
  anim_sel = 1
  draw_anim()
end

local function anim_pick(i)
  local _, _, fr = animdef(anim_n)
  if fr[i] then
    anim_sel = i
    draw_anim()
    select_item(fr[i][1])
  end
end

-- ---- the file ----

-- The graphics, and the map if it has changed.
local function save()
  local ok, err = pcall(savegfx, file)
  if not ok then
    status("NOT SAVED: SEE TEXT", 4)
    print(err)
    return false
  end
  dirty = false
  local saved = "SAVED " .. file
  if map and map_dirty then
    if not mp.save() then
      draw_tabs()
      return false
    end
    saved = saved .. " AND " .. map.name
  end
  status(saved)
  draw_tabs()
  return true
end

local start   -- (below)

local function open_other()
  local name, size, exists = ask_file(file)
  if name then
    cur, top, undo, redo, clip = {tile = 1, spr = 0}, {tile = 0, spr = 0}, {}, {}, nil
    start(name, size, exists)
  end
end

-- ---- the keys ----

local function move_pointer(dx, dy)
  local step = (tab ~= "map" and in_canvas(mx, my)) and Z or S
  mouse(mx + dx * step, my + dy * step)
  mx, my = mouse()
  if tab == "map" then mp.stroke_move() end   -- (what follows the pointer on the map)
end

local ACTIONS = {
  X = function() transform(function(x, y) return S - 1 - x, y end) end,
  Y = function() transform(function(x, y) return x, S - 1 - y end) end,
  T = function() transform(function(x, y) return y, S - 1 - x end) end,
  W = function() transform(function(x, y) return x, (y + 1) % S end) end,
  S = function() transform(function(x, y) return x, (y - 1) % S end) end,
  A = function() transform(function(x, y) return (x + 1) % S, y end) end,
  D = function() transform(function(x, y) return (x - 1) % S, y end) end,
  C = function() clip = item_string() status("COPIED") end,
  V = function() if clip then replace(clip) else status("NOTHING COPIED") end end,
  Z = function() undo_redo(undo, redo, "UNDO") end,
  G = function() grid = not grid draw_canvas() draw_buttons() end,
  E = function() if rgb_edit then rgb_close() else rgb_open() end end,
  U = function() set_back(1) end,
}

-- A key typed into the status line's line.
local function input_key(k)
  local i = input
  if k == "enter" then
    input = nil
    shown_status = nil
    i.done(i.text)
  elseif k == "escape" then
    input = nil
    status("")
  elseif k == "backspace" or k == "delete" then
    i.text = i.fresh and "" or i.text:sub(1, -2)
    i.fresh = false
  elseif #k == 1 and k ~= " " and CHARS:find(k:upper(), 1, true) then
    if i.fresh then i.text, i.fresh = "", false end
    if #i.label + #i.text < 320 // S - 1 then i.text = i.text .. k end
  end
end

local function on_key(k, kclick)
  if input then
    input_key(k)
    return
  end
  if ask then
    local a = ask
    if k == "y" or k == "Y" then
      ask = nil
      status("")
      a.yes()
    elseif k == "n" or k == "N" then
      ask = nil
      status("")
      if a.no then a.no() end
    elseif k == "escape" then
      ask = nil
      status("")
    end
    return
  end
  if keys_page then                                    -- the keys tab: its pages, and the way out; the rest does nothing here
    if k == "f1" then set_tab("tile")
    elseif k == "f2" then set_tab("spr")
    elseif k == "f3" then set_tab("anim")
    elseif k == "f4" then set_tab("map")
    elseif k == "f5" or k == "?" or k == "escape" or k == "tab" then set_tab(tab)
    elseif k == "pageup" or k == "up" or k == "left" or k == "," then keys_turn(-1)
    elseif k == "pagedown" or k == "down" or k == "right" or k == "." or k == " " then keys_turn(1)
    elseif k == "ctrl+s" then save()
    end
    return
  end
  if k == "f5" or k == "?" then
    show_keys()
    return
  end
  if tab == "map" and mp.key(k) then return end
  if rgb_edit then
    if k == "up" then rgb_change(1) return
    elseif k == "down" then rgb_change(-1) return
    elseif k == "pageup" then rgb_change(16) return
    elseif k == "pagedown" then rgb_change(-16) return
    elseif k == "left" then chan = (chan + 1) % 3 + 1 draw_colours() return
    elseif k == "right" then chan = chan % 3 + 1 draw_colours() return
    elseif k == "enter" or k == "escape" or k == "e" or k == "E" then rgb_close() return
    end
  end
  if k == "up" then move_pointer(0, -1)
  elseif k == "down" then move_pointer(0, 1)
  elseif k == "left" then move_pointer(-1, 0)
  elseif k == "right" then move_pointer(1, 0)
  elseif k == " " then if kclick then kclick(1) end
  elseif k == "enter" then if kclick then kclick(2) end
  elseif k == "escape" then
    if dirty or map_dirty then
      confirm("SAVE FIRST? Y N ESC", function() if save() then quit = true end end, function() quit = true end)
    else
      quit = true
    end
  elseif k == "ctrl+s" then save()
  elseif k == "ctrl+o" then
    if dirty or map_dirty then
      confirm("SAVE FIRST? Y N ESC", function() if save() then open_other() end end, open_other)
    else
      open_other()
    end
  elseif k == "ctrl+z" then undo_redo(undo, redo, "UNDO")
  elseif k == "ctrl+y" or k == "Z" then undo_redo(redo, undo, "REDO")
  elseif k == "f1" then set_tab("tile")
  elseif k == "f2" then set_tab("spr")
  elseif k == "f3" then set_tab("anim")
  elseif k == "f4" then set_tab("map")
  elseif k == "tab" then set_tab(({tile = "spr", spr = "anim", anim = "map", map = "tile"})[tab])
  elseif k == "delete" then replace(string.rep("\0", S * S))
  elseif k == "U" then set_back(-1)
  elseif k == "," or k == "pageup" then select_item(item() - 1)
  elseif k == "." or k == "pagedown" then select_item(item() + 1)
  elseif tab == "anim" and k == "<" then anim_table(-1)
  elseif tab == "anim" and k == ">" then anim_table(1)
  elseif tab == "anim" and (k == "m" or k == "M") then anim_mode()
  elseif tab == "anim" and k == "+" then anim_add()
  elseif tab == "anim" and (k == "-" or k == "backspace") then anim_del()
  elseif tab == "anim" and k == "[" then anim_ticks(-1)
  elseif tab == "anim" and k == "]" then anim_ticks(1)
  elseif k == "[" then choose_colour(1, A - 1)
  elseif k == "]" then choose_colour(1, A + 1)
  elseif #k == 1 and k >= "1" and k <= "8" then toggle_flag(k:byte() - 49)
  elseif #k == 1 then
    local u = k:upper()
    if u == "P" or u == "F" or u == "L" or u == "R" or u == "B" or u == "K" then
      tool = u
      pending = nil
      over = {}
      draw_canvas()
      draw_buttons()
    elseif ACTIONS[u] and k == u:lower() then
      ACTIONS[u]()
    end
  end
end

-- ---- the mouse ----

-- A button went down (from the mouse, or from the keys) where the pointer is.
local function press(btn, keys)
  local x, y = mx, my
  if y < S then                                                      -- the tabs
    local i = x // (4 * S) + 1
    if i <= 5 and x % (4 * S) < #tab_name(i) * S then
      if i <= 4 then set_tab(({"tile", "spr", "anim", "map"})[i])
      elseif keys_page then set_tab(tab)                             -- (the keys tab clicked again: back)
      else show_keys() end
    end
  elseif keys_page then                                              -- a page of the keys: the next one, the one before
    keys_turn(btn == 1 and 1 or -1)
  elseif tab == "map" then
    mp.click(btn, keys, x, y)
  elseif in_canvas(x, y) then
    canvas_press(btn, keys)
  elseif x >= 192 and y >= 16 and y < 144 then                       -- the sheet
    local n = (top[kind()] + (y - 16) // S) * SHEETC + (x - 192) // S
    select_item(n)
  elseif group_at(x, y) then                                         -- one of the group of four
    select_item(group_at(x, y))
  elseif tab == "tile" and x >= 128 and x < 192 and y >= 112 and y < 144 then   -- the flags
    toggle_flag(((y - 112) // 16) * 4 + (x - 128) // 16)
  elseif tab == "anim" then
    if y >= 160 and y < 192 then
      anim_pick((y - 160) // S * (320 // S) + x // S + 1)
    elseif y >= 144 and y < 144 + S then
      local c = x // S
      if c == 0 then anim_table(-1) elseif c == 4 then anim_table(1) elseif c >= 6 then anim_mode() end
    elseif y >= 192 and y < 192 + S then
      local c = x // S
      if c == 14 then anim_add() elseif c == 16 then anim_del() end
    end
  elseif x < 128 and y >= 160 and y < 224 then                       -- the palette
    choose_colour(btn, ((y - 160) // 4) * 16 + x // 8)
  elseif x >= 128 and y >= 144 and y < 144 + S and rgb_edit then    -- red, green or blue
    chan = math.min(3, (x - 128) // (4 * S) + 1)
    draw_colours()
  elseif x >= 128 and y >= 160 and y < 224 then                      -- the buttons
    local c, row = (x - 128) // S, (y - 160) // 16 + 1
    local k = c % 2 == 0 and BUTTONS[row][c // 2 + 1]
    if k then on_key((row == 1 or (k == "U" and btn == 2)) and k or k:lower()) end   -- (U with the right button: back)
  end
end

local function wheel_turned(w)
  if keys_page then
    keys_turn(-w)
  elseif tab == "map" then
    if mx >= 192 and my >= 16 and my < 144 then
      scroll_sheet(-w)
    elseif mp.in_view(mx, my) then
      mp.scroll(0, -2 * w)
    end
  elseif mx >= 192 and my >= 16 and my < 144 then
    scroll_sheet(-w)
  elseif tab == "anim" and my >= 160 and my < 192 then
    anim_ticks(w)
  elseif tab ~= "anim" and mx < 128 and my >= 160 and my < 224 then
    choose_colour(1, A + w)
  elseif rgb_edit then
    rgb_change(w)
  end
end

-- What is under the pointer, for the status line.
local function hover()
  local x, y = mx, my
  if keys_page then
    return key_pages > 1 and string.format("PAGE %d/%d PGUP PGDN", keys_page, key_pages) or "F5 OR ESC: BACK"
  elseif tab == "map" then
    return mp.hover(x, y)
  elseif in_canvas(x, y) then
    local px, py = canvas_xy()
    return string.format("X%02d Y%02d C%03d", px, py, pix[py * S + px + 1])
  elseif x >= 192 and y >= 16 and y < 144 then
    return string.format("%s %03d", kind() == "tile" and "TILE" or "SPRITE", (top[kind()] + (y - 16) // S) * SHEETC + (x - 192) // S)
  elseif group_at(x, y) then
    return string.format("%03d OF GROUP %03d-%03d", group_at(x, y), item() - item() % 4, item() - item() % 4 + 3)
  elseif tab ~= "anim" and x < 128 and y >= 160 and y < 224 then
    local c = ((y - 160) // 4) * 16 + x // 8
    local r, g, b = palette(c)
    return string.format("C%03d R%03dG%03dB%03d", c, r, g, b)
  elseif tab == "tile" and x >= 128 and x < 192 and y >= 112 and y < 144 then
    local k = ((y - 112) // 16) * 4 + (x - 128) // 16
    return ({"FLAG 1 SOLID", "FLAG 2 ONE-WAY", "FLAG 4 TRIGGER", "FLAG 8 GAME", "FLAG 16 GAME", "FLAG 32 GAME", "FLAG 64 GAME", "FLAG 128 GAME"})[k + 1]
  end
  return file .. (dirty and " *" or "")
end

local function draw_status()
  local s = input and input.label .. input.text .. "_" or millis() < msg_until and msg or hover()
  if s ~= shown_status then
    shown_status = s
    say(0, 224, s, 320 // S)
  end
end

-- ---- starting ----

start = function(name, size, exists, font_tiles)
  file = name
  gfx(size, plan(size, font_tiles or 0))
  keys_page = nil
  place_keys()
  palette("\0", -1, -1, -1)                 -- (every other character is its own colour in the strings this uses)
  if exists then
    local ok, err = pcall(loadgfx, name)
    if not ok then
      print(err)
      quit = true
      return
    end
  end
  dirty = false
  -- the letters for the editor's text: in the file's empty tiles, or in working tiles if it has not enough
  local ok, added = pcall(font, CHARS, WHITE, 1, 255)
  if not ok and not font_tiles then
    return start(name, size, exists, 64)       -- again, with working tiles for the letters (only then: they take 16 KB with tiles of 16)
  end
  if not ok then
    local ok2, err = pcall(font, CHARS, WHITE, W_FONT, W_FONT + 63)
    if not ok2 then
      print(err)
      quit = true
      return
    end
    status("FONT IN WORK TILES", 4)
  elseif added > 0 then
    dirty = true
    status(added == 1 and "1 TILE FOR A LETTER" or string.format("%d TILES FOR LETTERS", added), 4)
  end
  tiledef(T_BLANK, solid(0))
  tiledef(T_PANEL, solid(BLACK))
  tiledef(T_SEL, solid(BLUE))
  tiledef(T_POINTER, arrow())
  tiledef(T_FRAME, box(YELLOW, 0))
  tiledef(T_BOX0, box(GREY, 0))
  tiledef(T_BOX1, box(WHITE, YELLOW))
  tiledef(T_CHECK, checker())
  tiledef(T_OUT, solid(DARK))
  tiledef(T_GRID, grid_tile())
  tiledef(T_FRAMEB, box(RED, 0))
  tiledef(T_DIRTY, solid(RED))
  local m = {}
  for i = 0, S * S - 1 do m[i + 1] = ch((i % S + i // S) % 4 == 0 and YELLOW or 0) end   -- (yellow lines across it, slanting)
  tiledef(T_MARK, table.concat(m))
  -- the map is the graphics file's: opened again when the map tab is
  map, map_dirty, lay, vx, vy, mapB, mflip = nil, false, 1, 0, 0, 0, 0
  map_undo, map_redo, map_over, mstroke, mpending, input, ask = {}, {}, {}, nil, nil, nil, nil
  if tab == "map" then mp.ensure() end
  local cw = 128 // S
  for cy = 0, 64 // S - 1 do                 -- the palette: 16 x 16 swatches of 8 x 4 pixels
    for cx = 0, cw - 1 do
      local t = {}
      for py = 0, S - 1 do
        for px = 0, S - 1 do
          t[#t + 1] = ch(((cy * S + py) // 4) * 16 + (cx * S + px) // 8)
        end
      end
      tiledef(W_PAL + cy * cw + cx, table.concat(t))
    end
  end
  for n = 1, 3 do
    newmap(320 // S, 240 // S, n)
  end
  -- the pointer: in the middle of a map twice the screen's size, all blank, moved by its camera. Outside a map is tile 0, which is the file's
  -- (drawn on, it would cover the screen), so no edge of this one is ever on the screen.
  newmap(2 * (320 // S), 2 * (240 // S), 4)
  layer(4)
  tilefill(0, 0, 2 * (320 // S), 2 * (240 // S), T_BLANK)
  tile(320 // S, 240 // S, T_POINTER)
  actor_id = actor(0, 128, 16)
  group_id = actor(0, group_x(), 16)
  actorsize(group_id, 2, 2)
  mouse(mx, my)
  shown_status = nil
  draw_all()
end

-- ---- the program ----

-- (in a function of its own, whose locals do not count against the 200 the file's main function may have)
local function run()
  local name, size, exists = ask_file("DRAW.TGF")
  if not name then return end
  start(name, size, exists)
  while not quit do
    waitframe()
    local x, y, left, right, middle, wheel = mouse()
    if x ~= mx or y ~= my then
      mx, my = x, y
      if tab == "map" then mp.stroke_move() else stroke_move() end
    end
    parallax(4, 0, 0, 320 - mx, 240 - my)   -- the pointer's tile (at 320, 240 on its map) at mx, my
    local keyclick
    local k = key()
    while k and not quit do
      local before = keyclick
      on_key(k, function(b) keyclick = b end)
      if keyclick and not before then
        press(keyclick, true)
        keyclick = nil
      end
      k = key()
    end
    if quit then break end
    for b = 1, 2 do
      if click(b == 1 and "left" or "right") and not ask and not input then press(b, false) end
      local held = b == 1 and left or b == 2 and right
      if stroke and stroke.btn == b and not held then stroke_end() end
      if mstroke and mstroke.btn == b and not held then mp.stroke_end() end
    end
    if click("middle") and not keys_page then
      if tab == "map" then
        if mp.in_view(mx, my) then mp.pick() end
      elseif in_canvas(mx, my) then
        local px, py = canvas_xy()
        A = pix[py * S + px + 1]
        draw_colours()
      end
    end
    if wheel ~= 0 then wheel_turned(wheel) end
    draw_status()
  end
  print("Left the editor" .. ((dirty or map_dirty) and " without saving." or "."))
end
run()

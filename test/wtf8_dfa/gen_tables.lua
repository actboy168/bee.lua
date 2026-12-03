-- Generate the WTF-8 shift-DFA tables; run: luamake lua test/wtf8_dfa/gen_tables.lua

local ACC, S12, S13, S23, S14, S24, S34, E0, F0, F4, ERR =
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10

local NVALID = 10
local NCLASS = 12

local function byte_class(b)
    if b <= 0x7F then return 0 end
    if b <= 0x8F then return 1 end
    if b <= 0x9F then return 2 end
    if b <= 0xBF then return 3 end
    if b <= 0xC1 then return 4 end
    if b <= 0xDF then return 5 end
    if b == 0xE0 then return 6 end
    if b <= 0xEF then return 7 end
    if b == 0xF0 then return 8 end
    if b <= 0xF3 then return 9 end
    if b == 0xF4 then return 10 end
    return 11
end

local trans = {}
for s = 0, NVALID - 1 do
    trans[s] = {}
    for c = 0, NCLASS - 1 do
        trans[s][c] = ERR
    end
end

trans[ACC][0] = ACC
trans[ACC][5] = S12
trans[ACC][6] = E0
trans[ACC][7] = S13
trans[ACC][8] = F0
trans[ACC][9] = S14
trans[ACC][10] = F4

for c = 1, 3 do
    trans[S12][c] = ACC
    trans[S13][c] = S23
    trans[S23][c] = ACC
    trans[S14][c] = S24
    trans[S24][c] = S34
    trans[S34][c] = ACC
end

trans[E0][3] = S23
trans[F0][2] = S24
trans[F0][3] = S24
trans[F4][1] = S24

local words = {}
for c = 0, NCLASS - 1 do
    local w = 0
    for s = 0, NVALID - 1 do
        local target = trans[s][c]
        local off = target == ERR and 63 or target * 6
        w = w | (off << (s * 6))
    end
    words[c] = w
end

local lead_mask = { 0x7F, 0, 0, 0, 0, 0x1F, 0x0F, 0x0F, 0x07, 0x07, 0x07, 0 }

io.write("static const uint8_t wtf8_dfa_class[256] = {\n")
for i = 0, 255, 16 do
    local vals = {}
    for b = i, i + 15 do
        vals[#vals + 1] = tostring(byte_class(b))
    end
    io.write("    " .. table.concat(vals, ", ") .. ",\n")
end
io.write("};\n\n")

io.write("static const uint64_t wtf8_dfa_table[256] = {\n")
for i = 0, 255, 4 do
    local vals = {}
    for b = i, i + 3 do
        vals[#vals + 1] = string.format("0x%016XULL", words[byte_class(b)])
    end
    io.write("    " .. table.concat(vals, ", ") .. ",\n")
end
io.write("};\n\n")

io.write("static const uint8_t wtf8_dfa_lead_mask[12] = {\n    ")
for i = 1, NCLASS do
    if i > 1 then io.write(", ") end
    io.write(string.format("0x%02X", lead_mask[i]))
end
io.write(",\n};\n")

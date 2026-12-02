// The model of the modelled columns (spec/tans.md section 5): the blob a reader parses and a writer builds, and the
// decoding cells both derive from the frequencies.

#include <map>
#include <unordered_map>

#include "codec/internal.hpp"

namespace ccf
{

namespace
{

[[noreturn]] void bad_model(const std::string &rule, const std::string &what)
{
    refuse(Kind::Format, "model rule " + rule + ": " + what);
}

uint64_t get_varint(const uint8_t *&p, const uint8_t *end)
{
    uint64_t value = 0;
    for (int32_t i = 0; i < 10; i++)
    {
        if (p >= end)
            bad_model("M3", "a varint runs past the end of the model");
        const uint8_t byte = *p++;
        if (i == 9 && byte > 1)
            bad_model("M3", "a varint is 2^64 or more");
        value |= uint64_t(byte & 0x7f) << (7 * i);
        if (!(byte & 0x80))
        {
            if (byte == 0 && i > 0)
                bad_model("M3", "a varint is not canonical");
            return value;
        }
    }
    bad_model("M3", "a varint is longer than 10 bytes");
}

void put_varint(std::vector<uint8_t> &out, uint64_t value)
{
    while (value >= 0x80)
    {
        out.push_back(uint8_t(value | 0x80));
        value >>= 7;
    }
    out.push_back(uint8_t(value));
}

// Frequencies summing to `slots` from counts, every present symbol at least 1 (tans.md section 5.2). Returns false when
// more symbols are present than there are slots.
bool normalise(const uint64_t *counts, uint32_t alpha, uint32_t bits, uint32_t *freq)
{
    uint64_t total = 0;
    uint32_t present = 0;
    for (uint32_t s = 0; s < alpha; s++)
    {
        total += counts[s];
        present += counts[s] != 0;
    }
    std::fill(freq, freq + alpha, 0u);
    if (total == 0)
        return true;
    const uint64_t target = uint64_t(1) << bits;
    if (present > target)
        return false;
    uint64_t sum = 0;
    uint32_t largest = 0;
    for (uint32_t s = 0; s < alpha; s++)
    {
        if (!counts[s])
            continue;
        const uint64_t scaled = (counts[s] * target + total / 2) / total;
        freq[s] = scaled ? uint32_t(scaled) : 1;
        sum += freq[s];
        if (freq[s] > freq[largest])
            largest = s;
    }
    while (sum > target)
    {
        if (freq[largest] > (sum - target) + 1)
        {
            freq[largest] -= uint32_t(sum - target);
            sum = target;
            break;
        }
        uint32_t other = 0;
        for (uint32_t s = 0; s < alpha; s++)
            if (freq[s] > 1 && freq[s] > freq[other])
                other = s;
        freq[other]--;
        sum--;
    }
    freq[largest] += uint32_t(target - sum);
    return true;
}

} // namespace

bool build_cells(const uint32_t *symbols, const uint32_t *freqs, uint32_t present, uint32_t bits,
                 const std::vector<uint8_t> &extra, uint32_t *cells, uint16_t *positions, const uint32_t *cum)
{
    const uint32_t slots = 1u << bits;
    const uint32_t step = ((slots >> 1) + (slots >> 3) + 3) | 1u; // odd, so the walk visits every slot
    const uint32_t mask = slots - 1;
    uint16_t spread[1 << MAX_STATE_BITS];
    uint32_t next[MAX_ALPHABET], first[MAX_ALPHABET];
    uint32_t position = 0;
    for (uint32_t i = 0; i < present; i++)
    {
        next[symbols[i]] = first[symbols[i]] = freqs[i];
        for (uint32_t k = 0; k < freqs[i]; k++)
        {
            spread[position] = uint16_t(symbols[i]);
            position = (position + step) & mask;
        }
    }
    for (uint32_t i = 0; i < slots; i++)
    {
        const uint32_t s = spread[i];
        const uint32_t k = next[s]++;
        const uint32_t nb = bits - uint32_t(bit_length(k) - 1);
        const uint32_t nt = nb + (extra.empty() ? 0u : extra[s]);
        if (nt > uint32_t(MAX_NT))
            return false;
        cells[i] = ((k << nb) - slots) | nb << 12 | nt << 16 | s << 22;
        // The k-th occurrence of s, counted from its frequency, sits at `i`.
        if (positions)
            positions[cum[s] + (k - first[s])] = uint16_t(i);
    }
    return true;
}

void parse_model(Codec &codec, const uint8_t *blob, size_t length)
{
    Table &table = codec.table;
    const uint8_t *p = blob;
    const uint8_t *const end = blob + length;
    const size_t count = table.columns.size();
    codec.models.assign(count, ColumnModel{});
    codec.encoders.clear();
    for (size_t c = 0; c < count; c++)
    {
        Column &column = table.columns[c];
        if (column.token != TOKEN_RANK || column.coder != CODER_TANS)
            continue;
        if (end - p < 4)
            bad_model("M3", "the dictionary of column '" + column.name + "' is cut short");
        uint32_t entries;
        std::memcpy(&entries, p, 4);
        p += 4;
        if (entries < 1 || entries > uint32_t(DICTIONARY))
            bad_model("M1", "the dictionary of column '" + column.name + "' has " + std::to_string(entries) + " entries");
        column.dictionary.assign(entries, 0);
        int64_t previous = 0;
        for (uint32_t r = 0; r < entries; r++)
        {
            previous = wrap_add(previous, unzigzag(get_varint(p, end)));
            column.dictionary[r] = previous;
        }
        codec.models[c].dictionary_size = entries;
        derive_alphabet(column, int32_t(c));
    }
    for (size_t c = 0; c < count; c++)
    {
        const Column &column = table.columns[c];
        if (column.coder != CODER_TANS)
            continue;
        ColumnModel &model = codec.models[c];
        model.contexts = column.contexts;
        model.alpha = column.alpha;
        model.bits = column.state_bits;
        const uint32_t slots = 1u << model.bits;
        // Every context takes at least one byte, so a model too short for them is refused before its tables exist.
        if (uint64_t(model.contexts) > uint64_t(end - p))
            bad_model("M7", "column '" + column.name + "' declares " + std::to_string(model.contexts) +
                                " contexts and the model has " + std::to_string(end - p) + " bytes left");
        model.cells.assign(size_t(model.contexts) * slots, UNUSED_CELL);
        const std::vector<uint8_t> extra = extra_of(column);
        std::vector<uint32_t> symbols(model.alpha), freqs(model.alpha);
        for (uint32_t ctx = 0; ctx < model.contexts; ctx++)
        {
            const uint64_t present = get_varint(p, end);
            if (present > model.alpha)
                bad_model("M2", "column '" + column.name + "' context " + std::to_string(ctx) + " has " +
                                    std::to_string(present) + " symbols of an alphabet of " + std::to_string(model.alpha));
            uint64_t symbol = 0, sum = 0;
            for (uint64_t i = 0; i < present; i++)
            {
                const uint64_t gap = get_varint(p, end);
                const uint64_t fm1 = get_varint(p, end);
                if (gap >= model.alpha)
                    bad_model("M2", "a symbol gap of " + std::to_string(gap) + " in column '" + column.name + "'");
                symbol = i == 0 ? gap : symbol + gap + 1;
                if (symbol >= model.alpha)
                    bad_model("M2", "symbol " + std::to_string(symbol) + " of column '" + column.name +
                                        "' is outside its alphabet of " + std::to_string(model.alpha));
                if (fm1 >= slots)
                    bad_model("M5", "a frequency over " + std::to_string(slots) + " in column '" + column.name + "'");
                symbols[i] = uint32_t(symbol);
                freqs[i] = uint32_t(fm1 + 1);
                sum += fm1 + 1;
            }
            if (present == 0)
                continue;
            if (sum != slots)
                bad_model("M5", "the frequencies of column '" + column.name + "' context " + std::to_string(ctx) +
                                    " sum to " + std::to_string(sum) + ", not " + std::to_string(slots));
            if (!build_cells(symbols.data(), freqs.data(), uint32_t(present), model.bits, extra,
                             model.cells.data() + size_t(ctx) * slots, nullptr, nullptr))
                bad_model("M4", "column '" + column.name + "' has a symbol needing more than " + std::to_string(MAX_NT) +
                                    " bits in a step");
        }
    }
    if (p != end)
        bad_model("M6", std::to_string(end - p) + " bytes follow the model");
}

std::vector<uint8_t> build_model(Codec &codec, const Values &values)
{
    Table &table = codec.table;
    const size_t count = table.columns.size();
    std::vector<uint8_t> blob;
    bool any = false;
    for (const Column &column : table.columns)
        any = any || column.coder == CODER_TANS;
    codec.models.assign(count, ColumnModel{});
    codec.encoders.assign(count, EncoderTables{});
    if (!any)
        return blob;
    std::vector<const int64_t *> pointers(count);
    for (size_t c = 0; c < count; c++)
        pointers[c] = values.stored[c].data();
    auto chunk_of = [&](int32_t chunk) {
        const int64_t first = int64_t(chunk) * values.chunk_rows;
        return ChunkView{pointers.data(), first, int32_t(std::min<int64_t>(values.chunk_rows, values.rows - first))};
    };

    // The dictionary of a rank column: its most frequent coded integers, most frequent first, ties by value as an int64.
    std::vector<std::vector<int64_t>> dictionaries(count);
    for (size_t c = 0; c < count; c++)
    {
        Column &column = table.columns[c];
        if (column.coder != CODER_TANS || column.token != TOKEN_RANK)
            continue;
        std::vector<int64_t> all;
        std::vector<uint64_t> coded;
        all.reserve(size_t(values.rows));
        for (int32_t chunk = 0; chunk < values.chunks; chunk++)
        {
            coded_of(column, int32_t(c), chunk_of(chunk), coded);
            for (uint64_t m : coded)
                all.push_back(int64_t(m));
        }
        std::sort(all.begin(), all.end());
        std::vector<std::pair<int64_t, int64_t>> counted;
        for (size_t i = 0; i < all.size();)
        {
            size_t j = i;
            while (j < all.size() && all[j] == all[i])
                j++;
            counted.emplace_back(all[i], int64_t(j - i));
            i = j;
        }
        std::sort(counted.begin(), counted.end(), [](const auto &a, const auto &b) {
            return a.second != b.second ? a.second > b.second : a.first < b.first;
        });
        std::vector<int64_t> &list = dictionaries[c];
        for (size_t r = 0; r < std::min<size_t>(counted.size(), size_t(DICTIONARY)); r++)
            list.push_back(counted[r].first);
        if (list.empty())
            list.push_back(0); // a table without rows still states a dictionary: the model needs one entry
        column.dictionary = list;
        codec.models[c].dictionary_size = uint32_t(list.size());
        derive_alphabet(column, int32_t(c));
    }

    for (size_t c = 0; c < count; c++)
    {
        const Column &column = table.columns[c];
        if (column.coder != CODER_TANS || column.token != TOKEN_RANK)
            continue;
        const uint32_t entries = uint32_t(dictionaries[c].size());
        for (int32_t i = 0; i < 4; i++)
            blob.push_back(uint8_t(entries >> (8 * i)));
        int64_t previous = 0;
        for (int64_t value : dictionaries[c])
        {
            put_varint(blob, zigzag(wrap_sub(value, previous)));
            previous = value;
        }
    }

    for (size_t c = 0; c < count; c++)
    {
        const Column &column = table.columns[c];
        if (column.coder != CODER_TANS)
            continue;
        ColumnModel &model = codec.models[c];
        EncoderTables &tables = codec.encoders[c];
        const uint32_t alpha = column.alpha, contexts = column.contexts, bits = column.state_bits;
        const uint32_t slots = 1u << bits;
        model.contexts = contexts;
        model.alpha = alpha;
        model.bits = bits;
        // Counted chunk by chunk exactly as the encoder reads them: a chunk is where a lane's carried history restarts.
        std::vector<uint64_t> counts(size_t(contexts) * alpha, 0);
        Symbols symbols;
        for (int32_t chunk = 0; chunk < values.chunks; chunk++)
        {
            const ChunkView view = chunk_of(chunk);
            symbols_of(column, int32_t(c), model.dictionary_size, view, symbols);
            const int32_t steps = (view.rows + column.group - 1) / column.group;
            for (int32_t j = 0; j < steps; j++)
                counts[size_t(symbols.context[size_t(j)]) * alpha + symbols.symbol[size_t(j)]]++;
        }
        tables.freq.assign(size_t(contexts) * alpha, 0);
        tables.cum.assign(size_t(contexts) * alpha, 0);
        tables.positions.assign(size_t(contexts) * slots, 0);
        model.cells.assign(size_t(contexts) * slots, UNUSED_CELL);
        const std::vector<uint8_t> extra = extra_of(column);
        std::vector<uint32_t> present_symbols, present_freqs;
        for (uint32_t ctx = 0; ctx < contexts; ctx++)
        {
            uint32_t *freq = tables.freq.data() + size_t(ctx) * alpha;
            uint32_t *cum = tables.cum.data() + size_t(ctx) * alpha;
            if (!normalise(counts.data() + size_t(ctx) * alpha, alpha, bits, freq))
                refuse_column(Kind::Data, column, "context " + std::to_string(ctx) + " holds more than " +
                                                      std::to_string(slots) + " distinct symbols; raise state_bits");
            present_symbols.clear();
            present_freqs.clear();
            uint32_t running = 0;
            for (uint32_t s = 0; s < alpha; s++)
            {
                cum[s] = running;
                running += freq[s];
                if (freq[s])
                {
                    present_symbols.push_back(s);
                    present_freqs.push_back(freq[s]);
                }
            }
            const uint32_t present = uint32_t(present_symbols.size());
            put_varint(blob, present);
            int64_t previous = -1;
            for (uint32_t i = 0; i < present; i++)
            {
                put_varint(blob, uint64_t(int64_t(present_symbols[i]) - previous - 1));
                put_varint(blob, present_freqs[i] - 1);
                previous = present_symbols[i];
            }
            if (present &&
                !build_cells(present_symbols.data(), present_freqs.data(), present, bits, extra,
                             model.cells.data() + size_t(ctx) * slots, tables.positions.data() + size_t(ctx) * slots, cum))
                refuse_column(Kind::Data, column,
                              "a step needs more than " + std::to_string(MAX_NT) +
                                  " bits (a step of 64 bits is a negative step: a signed step wants zigzag, and a column "
                                  "of bit patterns wants planes)");
        }
    }
    if (blob.size() > size_t(4) << 20)
        refuse(Kind::Data, "the model is " + std::to_string(blob.size()) + " bytes, over the 4 MiB limit");
    return blob;
}

} // namespace ccf

// The C ABI: argument checks, the translation to the engine's types, and the one place exceptions stop.

#include <cstdlib>
#include <cstring>
#include <new>

#include "ccf.h"
#include "codec/destination.hpp"
#include "codec/isa.hpp"
#include "engine/container.hpp"
#include "engine/file.hpp"
#include "schema/schema.hpp"

// The header's CCF_API carries the export on Windows; elsewhere the definition says it, and the version script keeps
// everything else hidden.
#if defined(_WIN32)
#define CCF_EXPORT extern "C"
#else
#define CCF_EXPORT extern "C" __attribute__((visibility("default")))
#endif

struct ccf_file
{
    std::unique_ptr<ccf::File> file;
};

namespace
{

constexpr int32_t ABI_VERSION = 3;
thread_local std::string last_error;

int32_t status_of(ccf::Kind kind)
{
    switch (kind)
    {
    case ccf::Kind::Format: return CCF_FORMAT;
    case ccf::Kind::Schema: return CCF_SCHEMA;
    case ccf::Kind::Data: return CCF_DATA;
    case ccf::Kind::Argument: return CCF_ARGUMENT;
    }
    return CCF_INTERNAL;
}

// Runs `body`, which returns a non-negative result, and turns every refusal into a status and a message.
template <typename Body>
int64_t guarded(Body &&body)
{
    try
    {
        return body();
    }
    catch (const ccf::Error &error)
    {
        last_error = error.what();
        return status_of(error.kind);
    }
    catch (const std::bad_alloc &)
    {
        last_error = "out of memory";
        return CCF_INTERNAL;
    }
    catch (const std::exception &error)
    {
        last_error = std::string("internal error: ") + error.what();
        return CCF_INTERNAL;
    }
}

[[noreturn]] void bad_call(const std::string &message)
{
    ccf::refuse(ccf::Kind::Argument, message);
}

int64_t copy_text(const std::string &text, char *out, int64_t capacity)
{
    if (out != nullptr && capacity > 0)
    {
        const size_t n = std::min<size_t>(text.size(), size_t(capacity - 1));
        std::memcpy(out, text.data(), n);
        out[n] = '\0';
    }
    return int64_t(text.size());
}

const ccf::File &file_of(const ccf_file *handle)
{
    if (handle == nullptr)
        bad_call("a null file");
    return *handle->file;
}

// ccf.h's types are 1 .. 9; the codec's slot types are 0 .. 7 and have no U64.
int32_t slot_type(int32_t type)
{
    if (type >= CCF_I8 && type <= CCF_I64)
        return type - 1;
    if (type == CCF_F64)
        return ccf::SLOT_F64;
    bad_call("a destination slot has type " + std::to_string(type) + ", which is not an integer type up to 64 bits or CCF_F64");
}

} // namespace

CCF_EXPORT int32_t ccf_abi_version(void)
{
    return ABI_VERSION;
}

CCF_EXPORT const char *ccf_isa(void)
{
    return ccf::use_v4() ? "v4" : ccf::use_v3() ? "v3" : "baseline";
}

CCF_EXPORT const char *ccf_last_error(void)
{
    return last_error.c_str();
}

CCF_EXPORT int64_t ccf_vocabulary(char *out, int64_t capacity)
{
    return guarded([&] { return copy_text(ccf::schema::vocabulary_json(), out, capacity); });
}

CCF_EXPORT int64_t ccf_schema_normalize(const char *json, int64_t length, char *out, int64_t capacity)
{
    return guarded([&] {
        if (json == nullptr || length < 0)
            bad_call("no schema text");
        const ccf::Table table = ccf::schema::from_json(std::string_view(json, size_t(length)));
        ccf::schema::check(table, 0);
        return copy_text(ccf::schema::to_json(table), out, capacity);
    });
}

CCF_EXPORT int32_t ccf_open(const uint8_t *data, int64_t size, ccf_file **out)
{
    return int32_t(guarded([&] {
        if (data == nullptr || out == nullptr || size < 0)
            bad_call("no bytes to open");
        auto handle = std::make_unique<ccf_file>();
        handle->file = ccf::open_file(data, size_t(size));
        *out = handle.release();
        return int64_t(CCF_OK);
    }));
}

CCF_EXPORT void ccf_close(ccf_file *file)
{
    delete file;
}

CCF_EXPORT int32_t ccf_file_info(const ccf_file *file, ccf_info *out)
{
    return int32_t(guarded([&] {
        const ccf::File &f = file_of(file);
        if (out == nullptr)
            bad_call("no output");
        const ccf::Header &h = f.view.header;
        out->rows = int64_t(h.rows);
        out->chunk_rows = int32_t(h.chunk_rows);
        out->chunks = int32_t(h.chunk_count);
        out->columns = int32_t(h.column_count);
        out->index_column = f.view.index_column;
        out->version = h.version;
        out->reserved = 0;
        out->file_bytes = int64_t(f.view.size);
        return int64_t(CCF_OK);
    }));
}

CCF_EXPORT int32_t ccf_file_column(const ccf_file *file, int32_t index, ccf_column_info *out)
{
    return int32_t(guarded([&] {
        const ccf::File &f = file_of(file);
        if (out == nullptr || index < 0 || index >= f.column_count())
            bad_call("no such column");
        const ccf::Column &c = f.codec.table.columns[size_t(index)];
        out->name = c.name.c_str();
        out->word = c.bit_pattern ? 2 : c.instant_unit ? 3 : c.ordinal ? 4 : 1;
        // `width` is `signed << 2 | log2(bytes)`: I8, U8, I16, U16, ... in the order of ccf.h.
        out->stored_type = (c.width & 4 ? CCF_I8 : CCF_U8) + 2 * (c.width & 3);
        out->value_type = (out->word == 1 || out->word == 2) ? CCF_F64 : CCF_I64;
        out->grid = c.grid;
        out->unit = c.instant_unit;
        out->reserved = 0;
        return int64_t(CCF_OK);
    }));
}

CCF_EXPORT int64_t ccf_file_schema(const ccf_file *file, char *out, int64_t capacity)
{
    return guarded([&] { return copy_text(file_of(file).schema_json, out, capacity); });
}

CCF_EXPORT int32_t ccf_file_metadata_count(const ccf_file *file)
{
    return int32_t(guarded([&] { return int64_t(file_of(file).view.metadata.size()); }));
}

CCF_EXPORT int32_t ccf_file_metadata(const ccf_file *file, int32_t index, ccf_entry *out)
{
    return int32_t(guarded([&] {
        const ccf::File &f = file_of(file);
        if (out == nullptr || index < 0 || size_t(index) >= f.view.metadata.size())
            bad_call("no such metadata entry");
        const ccf::MetadataEntry &entry = f.view.metadata[size_t(index)];
        out->key = entry.key.c_str();
        out->value = entry.value.data();
        out->length = int64_t(entry.value.size());
        return int64_t(CCF_OK);
    }));
}

CCF_EXPORT int32_t ccf_file_index_range(const ccf_file *file, int64_t *first, int64_t *last)
{
    return int32_t(guarded([&] {
        const ccf::File &f = file_of(file);
        if (first == nullptr || last == nullptr)
            bad_call("no output");
        if (f.view.index_column < 0 || f.view.bounds.empty())
            return int64_t(0);
        *first = f.view.bounds.front().first;
        *last = f.view.bounds.back().last;
        return int64_t(1);
    }));
}

CCF_EXPORT int32_t ccf_range_rows(ccf_file *file, int64_t start, int64_t stop, int64_t *first_row, int64_t *rows)
{
    return int32_t(guarded([&] {
        const ccf::File &f = file_of(file);
        if (first_row == nullptr || rows == nullptr)
            bad_call("no output");
        const ccf::RowRange range = ccf::range_rows(f, start, stop);
        *first_row = range.first;
        *rows = range.rows;
        return int64_t(CCF_OK);
    }));
}

CCF_EXPORT int32_t ccf_read(const ccf_read_item *items, int32_t count, int32_t workers)
{
    return int32_t(guarded([&] {
        if (count < 0 || (count > 0 && items == nullptr))
            bad_call("no read items");
        std::vector<ccf::ReadItem> list(static_cast<size_t>(count));
        for (int32_t i = 0; i < count; i++)
        {
            const ccf_read_item &in = items[i];
            ccf::ReadItem &item = list[size_t(i)];
            if (in.file == nullptr || in.sink_count < 0 || (in.sink_count > 0 && in.sinks == nullptr))
                bad_call("read item " + std::to_string(i) + " is incomplete");
            item.file = in.file->file.get();
            item.first_row = in.first_row;
            item.rows = in.rows;
            for (int32_t k = 0; k < in.sink_count; k++)
            {
                const ccf_sink &sink = in.sinks[k];
                if (sink.slot_count < 0 || (sink.slot_count > 0 && sink.slots == nullptr) || (in.rows > 0 && sink.base == nullptr))
                    bad_call("a sink of read item " + std::to_string(i) + " is incomplete");
                ccf::SinkSpec spec;
                spec.base = sink.base;
                spec.stride = sink.stride;
                for (int32_t s = 0; s < sink.slot_count; s++)
                {
                    const ccf_slot &slot = sink.slots[s];
                    if (slot.offset < 0)
                        bad_call("a destination slot has a negative offset");
                    const int32_t type = slot_type(slot.type);
                    if (type != ccf::SLOT_I64 && slot.multiplier != 1)
                        bad_call("only a CCF_I64 destination takes a multiplier");
                    spec.slots.push_back(ccf::Slot{slot.column, type, slot.offset, slot.multiplier});
                }
                item.sinks.push_back(std::move(spec));
            }
        }
        return ccf::read_items(list, workers); // the chunks decoded
    }));
}

CCF_EXPORT int32_t ccf_verify(ccf_file *file, int32_t workers)
{
    return int32_t(guarded([&] {
        ccf::verify_file(file_of(file), workers);
        return int64_t(CCF_OK);
    }));
}

CCF_EXPORT int32_t ccf_encode(const char *schema_json, int64_t schema_length, const ccf_input *inputs, int32_t input_count,
                              int64_t rows, int32_t chunk_rows, const ccf_entry *metadata, int32_t metadata_count,
                              int32_t workers, uint8_t **out, int64_t *out_size)
{
    return int32_t(guarded([&] {
        if (schema_json == nullptr || schema_length < 0 || out == nullptr || out_size == nullptr || input_count < 0 ||
            (input_count > 0 && inputs == nullptr) || metadata_count < 0 || (metadata_count > 0 && metadata == nullptr))
            bad_call("an incomplete encode call");
        std::vector<ccf::Input> list;
        for (int32_t i = 0; i < input_count; i++)
        {
            if (inputs[i].name == nullptr)
                bad_call("an input has no name");
            list.push_back(ccf::Input{inputs[i].name, static_cast<const uint8_t *>(inputs[i].data), inputs[i].stride,
                                      inputs[i].type});
        }
        std::vector<ccf::MetadataEntry> entries;
        for (int32_t i = 0; i < metadata_count; i++)
        {
            if (metadata[i].key == nullptr || metadata[i].length < 0 || (metadata[i].length > 0 && metadata[i].value == nullptr))
                bad_call("a metadata entry is incomplete");
            entries.push_back(ccf::MetadataEntry{metadata[i].key,
                                                 std::vector<uint8_t>(metadata[i].value, metadata[i].value + metadata[i].length)});
        }
        const std::vector<uint8_t> bytes =
            ccf::encode_table(std::string(schema_json, size_t(schema_length)), list, rows, chunk_rows, std::move(entries), workers);
        void *copy = std::malloc(bytes.size() ? bytes.size() : 1);
        if (copy == nullptr)
            throw std::bad_alloc();
        std::memcpy(copy, bytes.data(), bytes.size());
        *out = static_cast<uint8_t *>(copy);
        *out_size = int64_t(bytes.size());
        return int64_t(CCF_OK);
    }));
}

// A container's bytes: a null pointer and a negative size are a wrong call.
static void container_bytes(const uint8_t *data, int64_t size)
{
    if (data == nullptr || size < 0)
        bad_call("no container bytes");
}

CCF_EXPORT int64_t ccf_container_create(int32_t slots, uint8_t *out, int64_t capacity)
{
    return guarded([&] {
        const std::vector<uint8_t> head = ccf::create_container(uint32_t(slots));
        if (out != nullptr && capacity >= int64_t(head.size()))
            std::memcpy(out, head.data(), head.size());
        return int64_t(head.size());
    });
}

CCF_EXPORT int32_t ccf_container_slots(const uint8_t *data, int64_t size)
{
    return int32_t(guarded([&] {
        container_bytes(data, size);
        return int64_t(ccf::parse_container(data, size_t(size)).slot_count);
    }));
}

CCF_EXPORT int32_t ccf_container_slot(const uint8_t *data, int64_t size, int32_t slot, uint64_t *offset, uint32_t *length)
{
    return int32_t(guarded([&] {
        container_bytes(data, size);
        if (offset == nullptr || length == nullptr || slot < 0)
            bad_call("no output, or a negative slot");
        const ccf::ContainerSlot s = ccf::read_slot(data, ccf::parse_container(data, size_t(size)), uint32_t(slot));
        if (!s.filled)
            return int64_t(CCF_SLOT_EMPTY);
        *offset = s.offset;
        *length = s.length;
        return int64_t(s.beyond(size_t(size)) ? CCF_SLOT_ABSENT : CCF_SLOT_FILLED);
    }));
}

CCF_EXPORT int32_t ccf_container_verify(const uint8_t *data, int64_t size, int32_t workers, ccf_container_report *report)
{
    return int32_t(guarded([&] {
        container_bytes(data, size);
        if (report == nullptr)
            bad_call("no output");
        const ccf::ContainerReport found = ccf::verify_container(data, size_t(size), workers);
        *report = ccf_container_report{found.filled, found.dead, found.dead_bytes, found.tail_bytes};
        return int64_t(CCF_OK);
    }));
}

CCF_EXPORT int32_t ccf_container_plan_put(const uint8_t *data, int64_t size, int32_t slot, const uint8_t *segment,
                                          int64_t segment_size, ccf_container_put *out)
{
    return int32_t(guarded([&] {
        container_bytes(data, size);
        if (segment == nullptr || segment_size < 0 || out == nullptr || slot < 0)
            bad_call("no segment bytes or no output, or a negative slot");
        const ccf::PutPlan plan = ccf::plan_segment_put(data, size_t(size), uint32_t(slot), segment, size_t(segment_size));
        out->cut = plan.cut;
        out->offset = plan.offset;
        out->slot_at = plan.slot_at;
        std::memcpy(out->slot, plan.slot, sizeof out->slot);
        return int64_t(CCF_OK);
    }));
}

CCF_EXPORT int32_t ccf_container_plan_add(int32_t slots, int32_t slot, uint64_t end, const uint8_t *segment, int64_t segment_size,
                                          ccf_container_put *out)
{
    return int32_t(guarded([&] {
        if (segment == nullptr || segment_size < 0 || out == nullptr || slots < 0 || slot < 0)
            bad_call("no segment bytes or no output, or a negative slot count or slot");
        const ccf::PutPlan plan = ccf::plan_segment_add(uint32_t(slots), uint32_t(slot), end, segment, size_t(segment_size));
        out->cut = plan.cut;
        out->offset = plan.offset;
        out->slot_at = plan.slot_at;
        std::memcpy(out->slot, plan.slot, sizeof out->slot);
        return int64_t(CCF_OK);
    }));
}

CCF_EXPORT void ccf_free(void *pointer)
{
    std::free(pointer);
}

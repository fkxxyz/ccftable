/* libccf: the C ABI of the CCF stored-table format (spec/ in this repository).
 *
 * A C subset that cffi can parse: no macros in declarations but CCF_API (which the binding strips), no inline code. Every function returns a status; 0 or a
 * positive count is success, a negative number is a refusal and ccf_last_error() describes it. The message belongs to
 * the calling thread and is valid until its next call into the library.
 *
 * A file is opened from bytes the caller keeps alive (a mapping) until ccf_close; the library never copies the payload.
 * Handles are immutable after ccf_open, and any number of threads may use one concurrently.
 * A schema is JSON text (docs/design.md "Schema form"); the library has no other schema structure.
 */
#ifndef CCF_H
#define CCF_H

#include <stdint.h>

/* Marks the functions the shared library exports. The library's own build defines CCF_BUILDING; a consumer defines
 * nothing. Elsewhere than Windows the version script (core/ccf.map) says what is exported. */
#if defined(_WIN32) && defined(CCF_BUILDING)
#define CCF_API __declspec(dllexport)
#else
#define CCF_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Statuses: the error classes of spec/format.md "Errors", plus a wrong call. */
enum {
    CCF_OK = 0,
    CCF_FORMAT = -1,   /* the bytes are not a readable file */
    CCF_SCHEMA = -2,   /* a declaration that breaks a rule, or JSON that is not a schema */
    CCF_DATA = -3,     /* values a writer cannot store exactly */
    CCF_ARGUMENT = -4, /* the caller's call is wrong: a null pointer, an unknown column, a destination too small */
    CCF_INTERNAL = -5  /* a failure of the library itself: an allocation, an unexpected exception */
};

/* Types of an array the caller hands over or receives. */
enum {
    CCF_I8 = 1, CCF_U8 = 2, CCF_I16 = 3, CCF_U16 = 4, CCF_I32 = 5, CCF_U32 = 6, CCF_I64 = 7, CCF_U64 = 8,
    CCF_F64 = 9
};

typedef struct ccf_file ccf_file;

typedef struct ccf_info {
    int64_t rows;
    int32_t chunk_rows;
    int32_t chunks;
    int32_t columns;
    int32_t index_column; /* -1 when the file has no index column */
    int32_t version;      /* the format version of the file */
    int32_t reserved;
    int64_t file_bytes;
} ccf_info;

typedef struct ccf_column_info {
    const char *name;     /* valid until ccf_close */
    int32_t word;         /* 1 int, 2 bits, 3 instant, 4 ordinal */
    int32_t stored_type;  /* CCF_I8 .. CCF_I64, the smallest type the word names */
    int32_t value_type;   /* CCF_F64 or CCF_I64 */
    int32_t grid;         /* the decimal places of an int column, 255 when each chunk states its own */
    int32_t unit;         /* an instant's unit: 1 s, 2 ms, 3 us, 4 ns; 0 for the other words */
    int32_t reserved;
} ccf_column_info;

/* One destination slot: where a column's rows go, and as what. Row `r` of the column is written at
 * `base + r * stride + offset` as `type`: an integer type receives the stored integer (refused when it does not fit),
 * CCF_F64 receives the value the word states (an `int` column's stored integer divided by 10^grid, a `bits` column's
 * pattern read as a double; an `instant` or `ordinal` column has no float form). CCF_U64 is not a destination type.
 * `multiplier` multiplies a CCF_I64 stored integer before it is written (an instant counted in milliseconds becoming
 * microseconds); it is 1 for every other type. */
typedef struct ccf_slot {
    int32_t column;
    int32_t type;
    int64_t offset;
    int64_t multiplier;
} ccf_slot;

/* A destination: row `r` of the item (its first row is the item's first_row) goes to `base + r * stride`, and each slot
 * puts one column at its offset inside that row. A flat array is a sink with one slot and a stride of its item size; a
 * structured array is one sink with a slot a field. A column has at most one slot in an item. */
typedef struct ccf_sink {
    uint8_t *base;
    int64_t stride;
    const ccf_slot *slots;
    int32_t slot_count;
    int32_t reserved;
} ccf_sink;

typedef struct ccf_read_item {
    ccf_file *file;
    int64_t first_row; /* the rows [first_row, first_row + rows) of the file */
    int64_t rows;
    const ccf_sink *sinks;
    int32_t sink_count;
    int32_t reserved;
} ccf_read_item;

/* One column of a table to write. An integer type gives the stored integers as they are (an `int` column's integers on
 * its fixed grid, an `instant`'s count, a `bits` column's patterns); CCF_F64 gives the values (an `int` column on a grid
 * the writer finds, or a `bits` column's doubles). A column whose grid is per chunk needs CCF_F64. */
typedef struct ccf_input {
    const char *name;   /* the schema's column of this name */
    const void *data;
    int64_t stride;     /* bytes from one row to the next */
    int32_t type;       /* CCF_I8 .. CCF_F64 */
    int32_t reserved;
} ccf_input;

typedef struct ccf_entry {
    const char *key;
    const uint8_t *value;
    int64_t length;
} ccf_entry;

CCF_API int32_t ccf_abi_version(void);
CCF_API const char *ccf_last_error(void);
/* The newest instruction set the decode loops run on: "baseline", "v3" (x86-64-v3) or "v4" (AVX-512; only the byte-plane
 * pass has a v4 copy, the rest runs v3). The library picks the newest the CPU supports; the environment variable
 * CCF_ISA=baseline|v3|v4 caps the choice. Every copy gives the same bits. */
CCF_API const char *ccf_isa(void);

/* Text out of the library goes to the caller's buffer and returns the length it needs (excluding the terminator); a
 * buffer that is too small gets a truncated, terminated text, so call again with the returned size + 1. */
CCF_API int64_t ccf_vocabulary(char *out, int64_t capacity);
CCF_API int64_t ccf_schema_normalize(const char *json, int64_t length, char *out, int64_t capacity);

CCF_API int32_t ccf_open(const uint8_t *data, int64_t size, ccf_file **out);
CCF_API void ccf_close(ccf_file *file);
CCF_API int32_t ccf_file_info(const ccf_file *file, ccf_info *out);
CCF_API int32_t ccf_file_column(const ccf_file *file, int32_t index, ccf_column_info *out);
CCF_API int64_t ccf_file_schema(const ccf_file *file, char *out, int64_t capacity);
CCF_API int32_t ccf_file_metadata_count(const ccf_file *file);
CCF_API int32_t ccf_file_metadata(const ccf_file *file, int32_t index, ccf_entry *out); /* valid until ccf_close */

/* The first value of the index column in the first row and the last value in the last row, from the index alone (nothing is
 * decoded). Returns 1 and sets both, or 0 when the file has no index column or no rows. */
CCF_API int32_t ccf_file_index_range(const ccf_file *file, int64_t *first, int64_t *last);

/* The first row and the number of rows whose index value v satisfies start <= v < stop. */
CCF_API int32_t ccf_range_rows(ccf_file *file, int64_t start, int64_t stop, int64_t *first_row, int64_t *rows);

/* Decodes a batch: one pool of `workers` threads (0: the number of cores, at most 8) decodes the chunks of every item.
 * Returns the number of chunks decoded (a chunk is decoded once for each item that wants a row of it). */
CCF_API int32_t ccf_read(const ccf_read_item *items, int32_t count, int32_t workers);

/* Decodes every frame of the file and checks it; 0 when the file is sound. */
CCF_API int32_t ccf_verify(ccf_file *file, int32_t workers);

/* Writes a whole table in one call, reads the result back and compares it with the input before returning it. The
 * bytes are allocated by the library: free them with ccf_free. */
CCF_API int32_t ccf_encode(const char *schema_json, int64_t schema_length, const ccf_input *inputs, int32_t input_count,
                   int64_t rows, int32_t chunk_rows, const ccf_entry *metadata, int32_t metadata_count,
                   int32_t workers, uint8_t **out, int64_t *out_size);
CCF_API void ccf_free(void *pointer);

/* Containers (spec/container.md): many CCF files, each in a numbered slot of one file. The functions work on the bytes of the
 * whole container, which the caller keeps alive (a mapping) while it uses what they return; a segment is opened with
 * ccf_open on the bytes at the offset a slot gives. The library never writes a file: ccf_container_plan_put says what to
 * write to a container that exists, ccf_container_plan_add what to write to one being written whole, and the caller writes
 * it in the order of "Writing" in the spec, under a lock of its own.
 * A refusal of the container or of a slot is CCF_FORMAT, and its message names the slot. */

/* What reading a slot found. */
enum {
    CCF_SLOT_EMPTY = 0,  /* no segment */
    CCF_SLOT_FILLED = 1, /* a segment inside the bytes given */
    CCF_SLOT_ABSENT = 2  /* a segment that ends beyond the bytes given: written after the caller looked */
};

/* What a verification found. */
typedef struct ccf_container_report {
    int64_t filled;     /* slots holding a segment, each of which was verified as a file */
    int64_t dead;       /* segments no slot names: replaced, or never committed */
    int64_t dead_bytes; /* their bytes */
    int64_t tail_bytes; /* bytes after the last complete segment: an unfinished append */
} ccf_container_report;

/* What a writer does to put a segment in a slot: cut the file to `cut` bytes, write zeros up to `offset` and the segment
 * there, make them durable, then write the 16 bytes `slot` at `slot_at` and make them durable. */
typedef struct ccf_container_put {
    uint64_t cut;
    uint64_t offset;
    uint64_t slot_at;
    uint8_t slot[16];
} ccf_container_put;

/* The head of a new container (the header and `slots` empty slots, 1 to 65,536): returns its size, and writes it to `out`
 * when `capacity` is at least that. */
CCF_API int64_t ccf_container_create(int32_t slots, uint8_t *out, int64_t capacity);

/* The number of slots, or a refusal of the container's header. */
CCF_API int32_t ccf_container_slots(const uint8_t *data, int64_t size);

/* Reads slot `slot`: returns CCF_SLOT_EMPTY, CCF_SLOT_FILLED or CCF_SLOT_ABSENT and, unless empty, sets the segment's
 * offset and length. A refused slot is CCF_FORMAT and leaves the others readable; a slot number outside the table is
 * CCF_ARGUMENT. */
CCF_API int32_t ccf_container_slot(const uint8_t *data, int64_t size, int32_t slot, uint64_t *offset, uint32_t *length);

/* Checks the container as a whole: every slot, the walk of the segments, and every live segment decoded as by ccf_verify
 * (`workers` as in ccf_read). Returns 0 and fills `report`, or CCF_FORMAT naming the slot (or the class of its segment's
 * refusal, prefixed by the slot). A caller that gets a refusal reads the length of its file again and, when it changed,
 * calls this once more on the new bytes. */
CCF_API int32_t ccf_container_verify(const uint8_t *data, int64_t size, int32_t workers, ccf_container_report *report);

/* Decides how to put `segment` (the bytes of a CCF file) in slot `slot`, without changing anything. `data` is the container
 * as it is on disk now, under the caller's lock. CCF_FORMAT for a segment that is not a file or a container that is
 * damaged outside `slot`, CCF_ARGUMENT for a wrong slot or a segment of 0 or 2^32 bytes or more. */
CCF_API int32_t ccf_container_plan_put(const uint8_t *data, int64_t size, int32_t slot, const uint8_t *segment,
                                       int64_t segment_size, ccf_container_put *out);

/* The same plan for a container written whole, whose bytes the caller does not hold: `slots` slots, `end` the end of the
 * segment written before this one (0 for the first), so the segment goes at the next multiple of 8 from `end` or from the
 * end of the slot table when that is later: `cut` is that start, `offset` where the segment goes, `slot` the 16 bytes
 * to keep for the head. CCF_FORMAT for a segment that is not a file; CCF_ARGUMENT for `slots` outside 1 to 65,536, a slot
 * outside the table, a segment of 0 or 2^32 bytes or more, or a container that would pass 2^63 - 1 bytes. */
CCF_API int32_t ccf_container_plan_add(int32_t slots, int32_t slot, uint64_t end, const uint8_t *segment, int64_t segment_size,
                                       ccf_container_put *out);

#ifdef __cplusplus
}
#endif
#endif

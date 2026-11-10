// jText::v002 — PUBLIC API DEFINITIONS (single source of truth).
//
// Include-fragment (no guard, includes nothing). Included INSIDE the
// jText::v002 namespace by jText.cpp (compiled into jtext_core), which first makes std
// visible with textual std #includes and provides the file-scope `fs` alias + std::literals.
// std names are spelled std:: (incl. std::size_t). Declarations live in jText.api.inc.

// ===================================================================
// Helpers
// ===================================================================

auto JTextFile::trim(std::string_view sv) -> std::string {
    if (sv.empty()) return {};

    auto is_space = [](char c) {
        return std::isspace(static_cast<unsigned char>(c));
    };

    auto first = std::find_if_not(sv.begin(), sv.end(), is_space);
    if (first == sv.end()) return {};

    auto last = std::find_if_not(sv.rbegin(), sv.rend(), is_space).base();
    return std::string(first, last);
}

void JTextFile::log_error(std::string_view msg, const std::source_location loc) {
    std::println(stderr, "Error at {}:{} : {}", loc.file_name(), loc.line(), msg);
}

// ===================================================================
// Header parsing
// ===================================================================

auto JTextFile::parse_header(std::string_view line) -> bool {
    if (line.starts_with("JText File - created "sv)) {
        date = trim(line.substr(21));
        return true;
    }
    if (line.starts_with("Purpose - "sv)) {
        purpose = trim(line.substr(10));
        return true;
    }
    if (line.starts_with("AutoID:"sv)) {
        auto value = trim(line.substr(7));
        if (value == "yes" || value == "YES" || value == "true") {
            auto_id = true;
        } else if (value == "no" || value == "NO" || value == "false") {
            auto_id = false;
        }
        return true;
    }
    if (line.starts_with("Case:"sv)) {
        auto value = trim(line.substr(5));
        if (value == "INSENSITIVE" || value == "insensitive") {
            case_mode = CaseMode::Insensitive;
        } else if (value == "Sensitive" || value == "sensitive") {
            case_mode = CaseMode::Sensitive;
        } else {
            log_error("Unknown Case value: " + std::string(value));
        }
        return true;
    }

    // More robust SQL metadata parsing
    if (line.starts_with("SQL Dialect:"sv)) {
        sql_dialect = trim(line.substr(line.find(':') + 1));
        return true;
    }
    if (line.starts_with("Table Name:"sv)) {
        table_name = trim(line.substr(line.find(':') + 1));
        return true;
    }

    return false;
}
// ===================================================================
// parse_entry - new marker format
// ===================================================================

namespace {

// One parsed data line as a JTextEntry. A multiline value is one field holding the
// value's lines joined with '\n'; written back, it is a multiline value again.
auto entry_from_line(jtext::parsed_line pl) -> JTextEntry
{
    JTextEntry e;
    e.number = pl.number;
    e.comment = std::move(pl.comment);
    if (pl.kind == jtext::line_kind::multiline_opener) {
        e.fields.emplace_back(pl.values.empty() ? std::string{} : std::move(pl.values[0]));
        return e;
    }
    e.delimiter = pl.fmt.bookend;
    e.level_sep = pl.fmt.raw_data() ? 0 : pl.fmt.separator;

    // Values are text (SPEC 2.6.1): "NULL" and "{NULL}" stay as written. U+001F was the
    // v0.7 compact-row null marker; it reads as {NULL}.
    auto& values = pl.values;
    if (!(values.size() == 1 && values[0].empty())) {
        for (auto& v : values) {
            if (v == "\x1F") e.fields.emplace_back(std::string{jtext::kNullValue});
            else e.fields.emplace_back(std::move(v));
        }
    }

    // Values are kept exactly as written, like a database: case_mode is a comparison
    // setting (see text_equal), never a reason to rewrite the text a later save stores.
    return e;
}

} // namespace

auto JTextFile::read_file(std::string_view filepath, std::string_view only_section)
    -> std::expected<void, std::string>
{
    std::ifstream in(std::string{filepath});
    if (!in) return std::unexpected{"Cannot open file: " + std::string(filepath)};
    auto parsed = jtext::parse_file_structure(in);
    if (!parsed) {
        return std::unexpected{std::format("{}: line {}: {}", filepath, parsed.error().line_no,
                                           parsed.error().message)};
    }

    warnings.clear();
    jtext_version = jtext::declared_version(*parsed);
    if (auto w = jtext::version_warning(jtext_version); !w.empty()) {
        std::println(stderr, "Warning: {}: {}", filepath, w);
        warnings.push_back(std::move(w));
    }
    // A byte that is not UTF-8 was read as Windows-1252 (SPEC 2.2: readers convert): one
    // warning per line; the next write is UTF-8.
    for (const auto& c : parsed->converted) {
        auto w = std::format("line {}: not UTF-8 at byte {} ({}); read as Windows-1252", c.line_no, c.byte, c.found);
        std::println(stderr, "Warning: {}: {}", filepath, w);
        warnings.push_back(std::move(w));
    }

    // Header: the light profile's "#" metadata, or the full profile's numbered
    // header lines by position (SPEC 2.3).
    for (const auto& m : parsed->metadata) parse_header(m);
    for (const auto& hl : parsed->header_lines) {
        if (hl.values.size() != 1) continue;
        const auto& value = hl.values[0];
        switch (hl.number) {
        case 2: date = value; break;
        case 3: purpose = value; break;
        case 5: parse_header("Case: " + value); break;
        case 6: sql_dialect = value; break;
        case 7: table_name = value; break;
        case 8: parse_header("AutoID: " + value); break;
        default: break;
        }
    }

    header_comments.clear();
    for (auto& c : parsed->header_comments) header_comments.push_back(std::move(c.text));

    for (auto& ps : parsed->sections) {
        if (!only_section.empty() && ps.name != only_section) continue;
        JTextSection sec;
        sec.name = ps.name;
        // A comment line stands before a data line; entries leave out the record
        // boundaries, so its place is counted in entries.
        std::size_t next_comment = 0;
        auto take_comments = [&](std::size_t data_index) {
            for (; next_comment < ps.data_comments.size() &&
                   ps.data_comments[next_comment].before <= data_index; ++next_comment)
                sec.comments.push_back({sec.entries.size(), std::move(ps.data_comments[next_comment].text)});
        };
        for (std::size_t d = 0; d < ps.data_lines.size(); ++d) {
            take_comments(d);
            if (ps.data_lines[d].number == 0) continue;   // record boundary
            sec.entries.push_back(entry_from_line(std::move(ps.data_lines[d])));
        }
        take_comments(ps.data_lines.size());
        sections.push_back(std::move(sec));
    }
    return {};
}

// ===================================================================
// Public API
// ===================================================================

auto JTextFile::read_full(std::string_view filepath) -> std::expected<void, std::string> {
    this->filename = std::string{filepath};   // ← store it

    return read_file(filepath, {});
}

auto JTextFile::read_section(std::string_view filepath, std::string_view section_name)
    -> std::expected<JTextSection, std::string>
{
    sections.clear();  // reuse internal storage

    auto res = read_file(filepath, section_name);
    if (!res) {
        return std::unexpected{res.error()};
    }

    if (sections.empty() || sections[0].name != section_name) {
        return std::unexpected{std::format("Section '{}' not found", section_name)};
    }

    JTextSection result = std::move(sections[0]);
    sections.clear();
    return result;
}

auto JTextFile::write(std::string_view filepath) const -> std::expected<void, std::string> {
    std::string target = std::string{filepath};
    if (target.empty() && !filename.empty()) {
        target = filename;
    }
    if (target.empty()) {
        return std::unexpected{"No filename provided"};
    }

    std::ofstream file(target);
    if (!file) return std::unexpected{"Cannot open file for writing: " + target};

    // Emit leading // comments (for stream-backed writer we do it here to get File Name)
    std::string purp = purpose.empty() ? "jText Data File" : purpose;
    write_file_comment_header(file, target, purp);  // related info can be passed by callers using the 4-arg form when known

    JTextWriter writer(file);

    // Copy header metadata
    writer.set_filename(target);
    writer.set_date(date);
    writer.set_purpose(purpose);
    writer.set_case_mode(case_mode);
    writer.set_sql_dialect(sql_dialect);
    writer.set_table_name(table_name);
    writer.set_auto_id(auto_id);

    writer.write_header();
    for (const auto& c : header_comments) writer.write_comment_line(c);

    for (const auto& sec : sections) {
        writer.begin_section(sec.name);
        writer.set_line_number_pad_width(jtext_line_pad_width_for_count(sec.entries.size()));
        std::size_t next_comment = 0;
        auto put_comments = [&](std::size_t before) {
            for (; next_comment < sec.comments.size() && sec.comments[next_comment].before <= before;
                 ++next_comment)
                writer.write_comment_line(sec.comments[next_comment].text);
        };
        for (std::size_t n = 0; n < sec.entries.size(); ++n) {
            put_comments(n);
            writer.append_entry(sec.entries[n]);
        }
        put_comments(sec.entries.size());
    }

    writer.finalize();
    return {};
}

auto JTextFile::validate() const -> std::expected<void, std::string> {
    std::vector<std::string> checks;
    std::size_t field_count = 0;
    bool has_field_list = false;
    bool has_data_section = false;
    bool field_list_before_data = true;

    std::println("=== JText Validation Check ===");

    // 1. Field List Exists?
    for (const auto& sec : sections) {
        if (sec.name == "Field List") {
            has_field_list = true;
            field_count = sec.entries.size();
            break;
        }
    }
    checks.push_back(has_field_list ? "✓ 1. Field List exists" : "✗ 1. No Field List found");

    if (!has_field_list) {
        for (const auto& s : checks) std::println("{}", s);
        return std::unexpected{"Validation failed: No Field List section."};
    }

    // 2. Field List has unique names and numbers
    std::unordered_set<std::string> name_set;
    std::vector<bool> number_set(field_count + 1, false);
    bool field_list_valid = true;

    for (const auto& sec : sections) {
        if (sec.name != "Field List") continue;

        for (const auto& e : sec.entries) {
            std::string name = trim(e.fields.empty() || !e.fields[0] ? "" : *e.fields[0]);

            if (name.empty()) {
                checks.push_back("✗ 2. Empty field name in Field List");
                field_list_valid = false;
            }
            if (name_set.contains(name)) {
                checks.push_back("✗ 2. Duplicate field name: " + name);
                field_list_valid = false;
            }
            name_set.insert(name);

            if (e.number == 0 || e.number > field_count) {
                checks.push_back(std::format("✗ 2. Invalid field number {} in Field List", e.number));
                field_list_valid = false;
            } else if (number_set[e.number]) {
                checks.push_back(std::format("✗ 2. Duplicate field number {}", e.number));
                field_list_valid = false;
            }
            number_set[e.number] = true;
        }
    }
    checks.push_back(field_list_valid ? "✓ 2. Field List has unique names and numbers"
                                      : "✗ 2. Field List has errors");

    if (!field_list_valid) {
        for (const auto& s : checks) std::println("{}", s);
        return std::unexpected{"Validation failed in Field List."};
    }

    // 3. Field List appears before any Data Section
    for (const auto& sec : sections) {
        if (sec.name == "Field List") break;
        if (sec.name == "Data Section") {
            field_list_before_data = false;
            break;
        }
    }
    checks.push_back(field_list_before_data ? "✓ 3. Field List appears before Data Section"
                                             : "✗ 3. Field List must appear before Data Section");

    // 4. Data Section (optional)
    for (const auto& sec : sections) {
        if (sec.name == "Data Section") {
            has_data_section = true;
            std::size_t last_num = 0;

            for (const auto& e : sec.entries) {
                if (e.number == 0) {
                    checks.push_back("✗ 4. Data entry with number 0");
                }
                if (e.number <= last_num) {
                    checks.push_back(std::format("✗ 4. Data numbers not strictly increasing ({} after {})",
                                                 e.number, last_num));
                }
                if (e.number > last_num + 1) {
                    std::println(stderr, "Warning: Skipped field number(s) in Data Section ({} after {})",
                                 e.number, last_num);
                }
                if (e.fields.size() > field_count) {
                    checks.push_back(std::format("✗ 4. Entry {} has too many fields ({})",
                                                 e.number, e.fields.size()));
                }
                last_num = e.number;
            }
        }
    }

    checks.push_back(has_data_section ? "✓ 4. Data Section present"
                                      : "✓ 4. No Data Section (optional - OK)");

    // Print all checks
    for (const auto& s : checks) {
        std::println("{}", s);
    }

    std::println("✅ Validation passed.");
    return {};
}

// ===================================================================
// JTextWriter implementation
// ===================================================================

namespace {

// The header block, each line opened by `lead` ("//" or "-- ").
void write_comment_header(std::ostream& os, std::string_view lead, std::string_view path,
                          std::string_view purpose, std::string_view related)
{
    auto now = std::chrono::system_clock::now();
    auto today = std::chrono::floor<std::chrono::days>(now);
    std::string date_str = std::format("{:%Y-%m-%d}", today);

    // The file's name only: a path would go stale when the file or its project moves.
    os << lead << "File:    " << std::filesystem::path(std::string(path)).filename().string() << "\n";
    os << lead << "Date:    " << date_str << "\n";
    os << lead << "Purpose: " << purpose << "\n";
    if (!related.empty()) {
        os << lead << "Related: " << related << "\n";
    }
    os << lead.substr(0, 2) << "\n";
}

} // namespace

void write_sql_comment_header(std::ostream& os,
                              std::string_view path,
                              std::string_view purpose,
                              std::string_view related) {
    write_comment_header(os, "-- ", path, purpose, related);
}

void write_file_comment_header(std::ostream& os,
                                   std::string_view path,
                                   std::string_view purpose,
                                   std::string_view related) {
    write_comment_header(os, "//", path, purpose, related);
    // End-of-text-header marker for consumers (e.g. binary log readers doing
    // safe prefix scan). Binary readers must *not* rely on getline after this.
    // See BinaryEventLogReader for the matching bounded rfind-based skip.
}

bool text_equal(std::string_view a, std::string_view b, CaseMode mode) noexcept {
    if (mode == CaseMode::Sensitive) return a == b;
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        const auto x = static_cast<unsigned char>(a[i]);
        const auto y = static_cast<unsigned char>(b[i]);
        if (std::toupper(x) != std::toupper(y)) return false;
    }
    return true;
}

std::size_t jtext_line_pad_width_for_count(std::size_t item_count) {
    // Two columns for field positions 1-99 (SPEC 3.7), wider only past that.
    return std::max<std::size_t>(2, std::to_string(item_count).size());
}

// Appends "<padded>N. " to `out`: the number right-aligned in pad_width columns.
static void append_jtext_line_number(std::string& out, std::size_t number, std::size_t pad_width)
{
    char digits[std::numeric_limits<std::size_t>::digits10 + 1];
    const auto written = std::to_chars(std::begin(digits), std::end(digits), number);
    const auto size = static_cast<std::size_t>(written.ptr - std::begin(digits));
    if (pad_width > size) out.append(pad_width - size, ' ');
    out.append(digits, size);
    out += ". ";
}

void write_jtext_line_number(std::ostream& out, std::size_t number, std::size_t pad_width) {
    std::string s;
    append_jtext_line_number(s, number, pad_width);
    out << s;
}

void write_jtext_hash_header(std::ostream& out,
                               std::string_view created_utc,
                               std::string_view purpose,
                               CaseMode case_mode,
                               std::string_view table_name,
                               std::string_view sql_dialect,
                               bool auto_id) {
    out << std::format("# JText File - created {}\n", created_utc);
    out << std::format("# Purpose - {}\n", purpose);
    out << std::format("# jText Version: {}\n", jtext::kFormatVersion);   // SPEC 2.3
    out << std::format("# Case: {}\n",
        case_mode == CaseMode::Insensitive ? "INSENSITIVE" : "Sensitive");
    if (!sql_dialect.empty()) {
        out << std::format("# SQL Dialect: {}\n", sql_dialect);
    }
    if (!table_name.empty()) {
        out << std::format("# Table Name: {}\n", table_name);
    }
    if (!sql_dialect.empty()) {
        out << std::format("# AutoID: {}\n", auto_id ? "yes" : "no");
        out << "# Note: Field types are user-defined and not validated. "
               "The SQL generator will use them as provided.\n";
    }
}

void write_light_section_banner(std::ostream& out, std::string_view section_name) {
    out << "-- " << section_name << " --\n\n";
}

void write_fields_include_line(std::ostream& out, std::string_view jtflds_path) {
    out << "# Fields: " << jtflds_path << "\n\n";
}

namespace {

void write_header_block(std::ostream& out,
                        std::string_view date,
                        std::string_view purpose,
                        CaseMode case_mode,
                        std::string_view sql_dialect,
                        std::string_view table_name,
                        bool auto_id)
{
    write_jtext_hash_header(out, date, purpose, case_mode, table_name, sql_dialect, auto_id);
    out << "\n";
}

// Bookends the writer may choose, most readable first. All are punctuation the
// SPEC allows in a formatter (printable ASCII, not alphanumeric, not whitespace);
// '[' and ']' are left out because "[]" is the raw-data marker.
static constexpr std::string_view kBookendChoices = "#^%~!@$&*+=:;?\"'(),./<>\\_`{}|-";
// A bookend choice as the char32_t the writer compares and returns (the choices are ASCII).
static constexpr char32_t ascii32(char c) { return static_cast<unsigned char>(c); }

// True when the parser would open a comment inside `field`: the bookend with a
// space on each side, a trailing " b" on the last field when a comment follows, or,
// on the line's first field, the bookend as its first character followed by a space
// or by the end of the line (SPEC 3.2).
static bool field_has_comment_marker(std::string_view field, char b, bool first, bool only,
                                     bool last_before_comment)
{
    if (first) {
        const auto t = field.substr(std::min(field.find_first_not_of(' '), field.size()));
        if (!t.empty() && t[0] == b && (t.size() > 1 ? t[1] == ' ' : only)) return true;
    }
    for (std::size_t i = 1; i < field.size(); ++i) {
        if (field[i] != b || field[i - 1] != ' ') continue;
        if (i + 1 < field.size() ? field[i + 1] == ' ' : last_before_comment) return true;
    }
    return false;
}

static std::string_view field_text(const std::optional<std::string>& f)
{
    return f ? std::string_view(*f) : std::string_view();
}

static std::string_view field_text(const std::string& f) { return f; }

static std::string_view field_text(std::string_view f) { return f; }

// A field as written: its text, or {NULL} for a field given no value (SPEC 2.6.1).
static std::string_view field_or_null(const std::optional<std::string>& f)
{
    return f ? std::string_view(*f) : jtext::kNullValue;
}

// A std::string, or a caller's view (append_row_views), is a value as given: "" is an
// empty value, written as nothing, never NULL.
static std::string_view field_or_null(const std::string& f) { return f; }

static std::string_view field_or_null(std::string_view f) { return f; }

// A field-1 row written with a record id the writer generated: the caller's fields with
// the id as field 1 (a row given no fields gets that one field). The row is scanned and
// written through this view, so it is never copied.
template <class Fields>
struct WithRecordId {
    const Fields& fields;
    std::string_view id;
    [[nodiscard]] std::size_t size() const { return std::max<std::size_t>(fields.size(), 1); }
};

template <class Fields>
static WithRecordId<Fields> with_record_id(const Fields& fields, std::string_view id)
{
    return WithRecordId<Fields>{fields, id};
}

// Field i of a row (a fields vector, a span of views, or a WithRecordId) as text for the scans, and as written.
template <class Fields>
static std::string_view text_at(const Fields& row, std::size_t i) { return field_text(row[i]); }

template <class Fields>
static std::string_view text_at(const WithRecordId<Fields>& row, std::size_t i)
{
    return i == 0 ? row.id : field_text(row.fields[i]);
}

template <class Fields>
static std::string_view written_at(const Fields& row, std::size_t i) { return field_or_null(row[i]); }

template <class Fields>
static std::string_view written_at(const WithRecordId<Fields>& row, std::size_t i)
{
    return i == 0 ? row.id : field_or_null(row.fields[i]);
}

// A generated record id as text, in a fixed buffer (20 bytes hold any int64, sign included).
struct RecordIdText {
    char bytes[20] = {};
    std::size_t size = 0;
    [[nodiscard]] std::string_view view() const { return {bytes, size}; }
};

static RecordIdText record_id_text(std::int64_t id)
{
    RecordIdText text;
    const auto written = std::to_chars(std::begin(text.bytes), std::end(text.bytes), id);
    text.size = static_cast<std::size_t>(written.ptr - std::begin(text.bytes));
    return text;
}

// Which ASCII bytes a row's data holds. The fallback formatter choices are tested against
// it, instead of searching every field once per choice.
struct AsciiSet {
    std::uint64_t low = 0;    // bytes 0-63
    std::uint64_t high = 0;   // bytes 64-127

    constexpr void add(char c)
    {
        const auto u = static_cast<unsigned char>(c);
        const std::uint64_t bit = std::uint64_t{1} << (u & 63u);
        if (u < 64) low |= bit;
        else if (u < 128) high |= bit;
    }

    [[nodiscard]] constexpr bool has(char c) const
    {
        const auto u = static_cast<unsigned char>(c);
        if (u >= 128) return false;
        return (((u < 64 ? low : high) >> (u & 63u)) & 1u) != 0;
    }
};

// One pass over every field of a row (multiline fields too): the ASCII bytes it holds.
template <class Row>
static AsciiSet ascii_in_row(const Row& row)
{
    AsciiSet set;
    for (std::size_t i = 0; i < row.size(); ++i)
        for (const char c : text_at(row, i)) set.add(c);
    return set;
}

// A row's AsciiSet, made on first use and then kept: most rows need no fallback choice
// and never pay for the pass, and a row that needs both choices makes it once.
template <class Row>
class LazyAsciiSet {
public:
    explicit LazyAsciiSet(const Row& row) : row_(row) {}
    const AsciiSet& get()
    {
        if (!set_) set_ = ascii_in_row(row_);
        return *set_;
    }

private:
    const Row& row_;
    std::optional<AsciiSet> set_;
};

// The default formatter: U+25AE splits fields, U+258C starts the comment (SPEC 3.1).
static constexpr char32_t kDefaultSplice  = U'▮';
static constexpr char32_t kDefaultComment = U'▌';

// A row the caller gave no comment character (0) is written with U+258C, or, when its
// data holds U+258C, with an ASCII choice that is not in its data, so the row reads
// back as written (SPEC 3.2). A comment character the caller set is kept as given.
// `has_default_comment` comes from scan_row, so a row without U+258C costs nothing more.
template <class Row>
static char32_t choose_bookend(char32_t requested, char32_t sep, const Row& row, bool has_comment,
                               bool has_default_comment, LazyAsciiSet<Row>& in_data)
{
    if (requested != 0) return requested;
    if (!has_default_comment && sep != kDefaultComment) return kDefaultComment;
    for (const char b : kBookendChoices)
        if (ascii32(b) != sep && !in_data.get().has(b)) return ascii32(b);
    // Every choice is somewhere in the data: take the first the parser cannot
    // mistake for a comment marker.
    for (const char b : kBookendChoices) {
        if (ascii32(b) == sep) continue;
        bool clash = false;
        for (std::size_t i = 0; i < row.size() && !clash; ++i)
            clash = field_has_comment_marker(text_at(row, i), b, i == 0, row.size() == 1,
                                             has_comment && i + 1 == row.size());
        if (!clash) return ascii32(b);
    }
    return '#';
}

// What one pass over a row's data finds. sep_field is the 1-based number of the first
// field holding the row's separator, or 0: such a field reads back as two fields and
// the reader cannot tell where the split was, so the caller must give that row a
// separator that is not in its data.
struct RowScan {
    std::size_t sep_field = 0;
    bool has_default_comment = false;   // U+258C is in the data
    bool has_newline = false;           // a field is a multiline value
};

// One pass over a row's data: is U+258C anywhere, and which field (1-based) first holds
// `sep`. A plain byte loop over each character's first byte: it measured faster than an
// eight-byte (SWAR) scan here, and the compiler vectorizes it for long fields. This runs
// for every row written; a field whose first-byte test hits is then searched for the
// whole character.
template <class Row>
static RowScan scan_row(const Row& row, char32_t sep)
{
    // A field holding a newline is written as a multiline value, whose lines are
    // verbatim: its comment character and separator do not matter.
    static constexpr jtext::utf8_char comment = jtext::utf8_char_of(kDefaultComment);
    RowScan scan;
    const jtext::utf8_char needle = jtext::utf8_char_of(sep);
    const char sep_lead = needle.bytes[0];
    const char comment_lead = comment.bytes[0];
    for (std::size_t i = 0; i < row.size(); ++i) {
        const std::string_view text = text_at(row, i);
        unsigned char lead = 0, found = 0, newline = 0;
        for (const char c : text) {
            lead |= static_cast<unsigned char>(c == comment_lead);
            found |= static_cast<unsigned char>(c == sep_lead);
            newline |= static_cast<unsigned char>(c == '\n');
        }
        if (newline) {
            scan.has_newline = true;
            continue;
        }
        if (found && needle.size > 1) found = text.find(needle.view()) != std::string_view::npos;
        if (lead) scan.has_default_comment |= text.find(comment.view()) != std::string_view::npos;
        if (found && sep != 0 && scan.sep_field == 0) scan.sep_field = i + 1;
    }
    return scan;
}

// A row the caller gave no separator (level_sep 0) whose data holds U+25AE is written
// with the first ASCII choice that is not in its data (any field, multiline ones too).
// 0 when every choice is.
static char32_t choose_splice(char32_t requested_bookend, const AsciiSet& in_data)
{
    for (const char b : kBookendChoices) {
        if (b == '#' || ascii32(b) == requested_bookend) continue;
        if (!in_data.has(b)) return ascii32(b);
    }
    return 0;
}

// How one row is written: its separator and bookend, or the field that makes it a bad
// row (the caller's separator is in that field's data).
struct RowFormat {
    char32_t sep = kDefaultSplice;
    char32_t bookend = kDefaultComment;
    std::size_t bad_field = 0;
    bool bad_comment = false;   // the comment holds a line break: a comment is one line
    bool multiline = false;     // a field holds a newline: append_multiline_record
};

template <class Row>
static RowFormat row_format(char32_t requested_bookend, char32_t level_sep, const Row& row,
                            std::string_view comment)
{
    const bool has_comment = !comment.empty();
    const char32_t sep = level_sep != 0 ? level_sep : kDefaultSplice;
    const RowScan scan = scan_row(row, sep);
    LazyAsciiSet<Row> in_data(row);   // shared by choose_splice and choose_bookend
    RowFormat f;
    f.sep = sep;
    f.bad_comment = comment.find_first_of("\r\n") != std::string_view::npos;
    if (scan.sep_field) {
        if (level_sep != 0) {
            f.bad_field = scan.sep_field;
            return f;
        }
        f.sep = choose_splice(requested_bookend, in_data.get());
        if (f.sep == 0) {
            f.sep = kDefaultSplice;
            f.bad_field = scan.sep_field;
            return f;
        }
    }
    f.bookend = choose_bookend(requested_bookend, f.sep, row, has_comment, scan.has_default_comment, in_data);
    f.multiline = scan.has_newline;
    return f;
}

// True when a generated record id could change how its row is formatted: a negative id
// holds '-', which is a bookend choice, and a digit separator may be one of its digits.
// Otherwise the id (digits only) is no different to the formatter from the empty field
// it fills, and the row's format stands.
static bool record_id_may_change_format(std::string_view id, char32_t level_sep)
{
    return id.starts_with('-') || (level_sep >= U'0' && level_sep <= U'9');
}

// Appends one compact row: "<N>. <splice><comment> f1<splice>f2 <comment> text\n" (SPEC 3.1).
// The two-character formatter <splice><comment>, e.g. |# or |^: the comment character
// can differ per row so values may contain " # "; the comment marker is that character
// with a space on each side.
template <class Row>
static void append_row_line(std::string& out, std::size_t number, const Row& row, std::string_view comment,
                            std::size_t pad_width, char32_t sep_cp, char32_t bookend_cp)
{
    append_jtext_line_number(out, number, pad_width);
    const jtext::utf8_char sep = jtext::utf8_char_of(sep_cp);
    const jtext::utf8_char bookend = jtext::utf8_char_of(bookend_cp);
    out += sep.view();
    out += bookend.view();
    out += ' ';
    for (std::size_t i = 0; i < row.size(); ++i) {
        if (i > 0) out += sep.view();
        out += written_at(row, i);
    }
    if (!comment.empty()) {
        out += ' ';
        out += bookend.view();
        out += ' ';
        out += comment;
    }
    out += '\n';
}

// A row with a field that holds a newline (SPEC 5): the fields before it
// are a compact row, that field is a multiline value on its own numbered line, and
// the fields after it continue at the next position. Value lines and the closer are
// indented to the column of the "[*", so every marker lines up. The row's comment
// goes on its first line. Appended to `out`.
template <class Row>
static void append_multiline_record(std::string& out, std::size_t number, const Row& row,
                                    std::string_view comment, char32_t sep_cp,
                                    char32_t bookend_cp, std::size_t pad_width)
{
    const jtext::utf8_char sep = jtext::utf8_char_of(sep_cp);
    const jtext::utf8_char bookend = jtext::utf8_char_of(bookend_cp);
    const auto multiline = [&](std::size_t i) {
        return text_at(row, i).find('\n') != std::string_view::npos;
    };
    bool comment_written = comment.empty();
    std::size_t i = 0;
    while (i < row.size()) {
        const std::size_t line_start = out.size();
        append_jtext_line_number(out, number + i, pad_width);
        if (multiline(i)) {
            // The value lines line up under the "[*": the width of "<padded>N. ".
            const std::size_t indent = out.size() - line_start;
            out += "[*";
            if (!comment_written) { out += " # "; out += comment; comment_written = true; }
            out += '\n';
            std::string_view text = text_at(row, i);
            for (;;) {
                const auto nl = text.find('\n');
                const auto line = text.substr(0, nl);
                out.append(indent, ' ');
                out += "**";
                if (!line.empty()) { out += ' '; out += line; }
                out += '\n';
                if (nl == std::string_view::npos) break;
                text.remove_prefix(nl + 1);
            }
            out.append(indent, ' ');
            out += "*]\n";
            ++i;
            continue;
        }
        out += sep.view();
        out += bookend.view();
        out += ' ';
        const std::size_t first = i;
        for (; i < row.size() && !multiline(i); ++i) {
            if (i > first) out += sep.view();
            out += written_at(row, i);
        }
        if (!comment_written) {
            out += ' ';
            out += bookend.view();
            out += ' ';
            out += comment;
            comment_written = true;
        }
        out += '\n';
    }
}

// Light profile: a section opens with "-- Name --" and closes with "-- End Name --".
void write_section_header(std::ostream& out, std::string_view name)
{
    out << std::format("-- {} --\n", name);
}

void write_section_closer(std::ostream& out, std::string_view name)
{
    out << std::format("-- End {} --\n", name);
}

} // anonymous namespace

JTextWriter::JTextWriter(std::ostream& stream)
    : out_(&stream), owns_stream_(false)
{
}

JTextWriter::JTextWriter(std::string_view filepath)
{
    auto* file = new std::ofstream(std::string{filepath});
    if (!file->is_open()) {
        delete file;
        throw std::runtime_error("JTextWriter: failed to open file: " + std::string(filepath));
    }
    out_ = file;
    owns_stream_ = true;
    source_path_ = std::string{filepath};
    filename_ = std::filesystem::path(source_path_).filename().string();
}

JTextWriter::~JTextWriter()
{
    if (out_ && !finalized_) {
        try {
            finalize();
        } catch (...) {
            // best effort in destructor
        }
    }
    if (owns_stream_) {
        delete out_;
    }
}

JTextWriter::JTextWriter(JTextWriter&& other) noexcept
    : out_(other.out_),
      owns_stream_(other.owns_stream_),
      header_written_(other.header_written_),
      finalized_(other.finalized_),
      date_(std::move(other.date_)),
      purpose_(std::move(other.purpose_)),
      case_mode_(other.case_mode_),
      sql_dialect_(std::move(other.sql_dialect_)),
      table_name_(std::move(other.table_name_)),
      auto_id_(other.auto_id_),
      auto_batch_size_(other.auto_batch_size_),
      pending_batch_(std::move(other.pending_batch_)),
      pending_count_(std::exchange(other.pending_count_, 0)),
      scratch_(std::move(other.scratch_)),
      line_pad_width_(other.line_pad_width_),
      bad_row_policy_(other.bad_row_policy_),
      skipped_rows_(other.skipped_rows_),
      section_(std::move(other.section_)),
      section_open_(other.section_open_),
      profile_(other.profile_),
      full_block_(other.full_block_),
      fields_written_(other.fields_written_),
      record_id_seed_(other.record_id_seed_),
      record_id_step_(other.record_id_step_),
      last_record_id_(other.last_record_id_),
      source_path_(std::move(other.source_path_)),
      filename_(std::move(other.filename_))
{
    other.out_ = nullptr;
    other.owns_stream_ = false;
}

JTextWriter& JTextWriter::operator=(JTextWriter&& other) noexcept
{
    if (this != &other) {
        if (owns_stream_ && out_) delete out_;

        out_ = other.out_;
        owns_stream_ = other.owns_stream_;
        header_written_ = other.header_written_;
        finalized_ = other.finalized_;
        date_ = std::move(other.date_);
        purpose_ = std::move(other.purpose_);
        case_mode_ = other.case_mode_;
        sql_dialect_ = std::move(other.sql_dialect_);
        table_name_ = std::move(other.table_name_);
        auto_id_ = other.auto_id_;
        auto_batch_size_ = other.auto_batch_size_;
        pending_batch_ = std::move(other.pending_batch_);
        pending_count_ = std::exchange(other.pending_count_, 0);
        scratch_ = std::move(other.scratch_);
        line_pad_width_ = other.line_pad_width_;
        record_id_seed_ = other.record_id_seed_;
        record_id_step_ = other.record_id_step_;
        last_record_id_ = other.last_record_id_;
        bad_row_policy_ = other.bad_row_policy_;
        skipped_rows_ = other.skipped_rows_;
        section_ = std::move(other.section_);
        section_open_ = other.section_open_;
        profile_ = other.profile_;
        full_block_ = other.full_block_;
        fields_written_ = other.fields_written_;
        source_path_ = std::move(other.source_path_);
        filename_ = std::move(other.filename_);

        other.out_ = nullptr;
        other.owns_stream_ = false;
    }
    return *this;
}

void JTextWriter::set_filename(std::string_view name)
{
    filename_ = std::filesystem::path(std::string(name)).filename().string();
}
// The header setters: the header is written once, so a value set after it would be lost.
void JTextWriter::set_date(std::string_view d) { JTEXT_PRE(!header_written_); date_ = d; }
void JTextWriter::set_purpose(std::string_view p) { JTEXT_PRE(!header_written_); purpose_ = p; }
void JTextWriter::set_case_mode(CaseMode mode) { JTEXT_PRE(!header_written_); case_mode_ = mode; case_set_ = true; }
void JTextWriter::set_sql_dialect(std::string_view dialect) { JTEXT_PRE(!header_written_); sql_dialect_ = dialect; }
void JTextWriter::set_table_name(std::string_view name) { JTEXT_PRE(!header_written_); table_name_ = name; }
void JTextWriter::set_auto_id(bool enabled) { JTEXT_PRE(!header_written_); auto_id_ = enabled; auto_id_set_ = true; }
void JTextWriter::set_exact_header(bool exact) noexcept { JTEXT_PRE(!header_written_); exact_header_ = exact; }
void JTextWriter::set_profile(JTextProfile profile) noexcept { JTEXT_PRE(!header_written_); profile_ = profile; }
void JTextWriter::set_header_comment(std::size_t number, std::string_view text)
{
    JTEXT_PRE(!header_written_);
    JTEXT_PRE(number >= 1 && number <= 8);   // header lines 1 filename ... 8 auto id
    header_comments_[number] = text;
}
void JTextWriter::add_header_comment_line(std::size_t number, std::string_view text)
{
    JTEXT_PRE(!header_written_);
    JTEXT_PRE(number <= 8);                  // before header line 1..8; 0 = after the last
    header_comment_lines_[number].emplace_back(text);
}

void JTextWriter::set_record_id_start(std::int64_t seed, std::int64_t step)
{
    record_id_seed_ = seed;
    record_id_step_ = (step == 0) ? 1 : step;
    last_record_id_.reset();
}

std::int64_t JTextWriter::take_record_id()
{
    const std::int64_t id = last_record_id_ ? *last_record_id_ + record_id_step_ : record_id_seed_;
    last_record_id_ = id;
    return id;
}

// Track the id an incoming record already carries, so generated ids continue
// past it (largest so far for a positive step, smallest for a negative one).
// A non-integer value is left for the validator to report.
void JTextWriter::note_record_id(std::string_view value)
{
    if (!value.empty() && value.front() == '+') value.remove_prefix(1);
    std::int64_t id = 0;
    auto [p, ec] = std::from_chars(value.data(), value.data() + value.size(), id);
    if (value.empty() || ec != std::errc{} || p != value.data() + value.size()) return;
    if (!last_record_id_ || (record_id_step_ > 0 ? id > *last_record_id_ : id < *last_record_id_)) {
        last_record_id_ = id;
    }
}

bool JTextWriter::record_id_missing(const JTextEntry& entry)
{
    // Only a field-1 line carries the record id (the number is a field position).
    if (entry.number != 1) return false;
    const bool missing = entry.fields.empty() || !entry.fields[0] || entry.fields[0]->empty();
    if (!missing) note_record_id(*entry.fields[0]);
    return missing;
}

void JTextWriter::set_line_number_pad_width(std::size_t width) { line_pad_width_ = width; }

void JTextWriter::write_header()
{
    ensure_not_finalized();
    if (header_written_) return;

    if (!out_) return;

    // Emit the standardized top-of-file // comment header if we know the source path
    // (i.e. when constructed with filename, not raw stream). For stream case the
    // caller (e.g. JTextSplitEventLog or JTextFile::write) may emit it first.
    if (!source_path_.empty()) {
        std::string purp = purpose_.empty() ? "jText Data File" : purpose_;
        write_file_comment_header(*out_, source_path_, purp);
    }

    header_written_ = true;
    if (profile_ == JTextProfile::Full) {
        *out_ << "=== jText File ===\n";
        std::string date = date_;
        if (date.empty()) {
            date = std::format("{:%Y-%m-%d}", std::chrono::floor<std::chrono::days>(
                                                  std::chrono::system_clock::now()));
        }
        if (!filename_.empty()) write_full_header_line(1, filename_);
        if (!exact_header_ || !date_.empty()) write_full_header_line(2, date);   // (comments: write_full_header_line)
        if (!purpose_.empty()) write_full_header_line(3, purpose_);
        write_full_header_line(4, jtext::kFormatVersion);
        if (!exact_header_ || case_set_)
            write_full_header_line(5, case_mode_ == CaseMode::Insensitive ? "Insensitive" : "Sensitive");
        if (!sql_dialect_.empty()) write_full_header_line(6, sql_dialect_);
        if (!table_name_.empty()) write_full_header_line(7, table_name_);
        if (!exact_header_ || auto_id_set_) write_full_header_line(8, auto_id_ ? "true" : "false");
        if (auto it = header_comment_lines_.find(0); it != header_comment_lines_.end())
            for (const auto& t : it->second) *out_ << (t.empty() ? std::string("//") : "// " + t) << '\n';
        out_->put('\n');
        return;
    }
    write_header_block(*out_, date_, purpose_, case_mode_,
                       sql_dialect_, table_name_, auto_id_);
}

// One numbered header line: the value with a formatter that cannot clash with it, after
// its comment lines, with its comment.
void JTextWriter::write_full_header_line(std::size_t number, std::string_view value)
{
    if (auto it = header_comment_lines_.find(number); it != header_comment_lines_.end())
        for (const auto& t : it->second) *out_ << (t.empty() ? std::string("//") : "// " + t) << '\n';
    const auto c = header_comments_.find(number);
    const std::string comment = c == header_comments_.end() ? std::string{} : c->second;
    const std::vector<std::string> fields{std::string(value)};
    const RowFormat fmt = row_format(0, 0, fields, comment);
    scratch_.clear();
    append_row_line(scratch_, number, fields, comment, 2, fmt.sep, fmt.bookend);
    *out_ << scratch_;
}

void JTextWriter::close_full_section()
{
    if (full_block_ == FullBlock::fields) *out_ << "=== End Fields ===\n";
    if (full_block_ == FullBlock::data) *out_ << "=== End Data ===\n";
    full_block_ = FullBlock::none;
    if (section_open_) *out_ << "=== End Section ===\n\n";
    section_open_ = false;
}

// The Full-profile blocks (include, template, Fields, Data) belong inside a Full-profile
// section; a Light file has none of them, and nothing but records follows the Data block.
void JTextWriter::write_include(std::string_view kind, std::string_view path)
{
    JTEXT_PRE(profile_ == JTextProfile::Full);
    JTEXT_PRE(section_open_);
    JTEXT_PRE(full_block_ != FullBlock::data);
    ensure_header();
    ensure_not_finalized();
    if (!out_) return;
    *out_ << std::format("=== <#include#> {}: {} ===\n", kind, path);
}

void JTextWriter::write_template(std::string_view name, std::string_view body, std::string_view comment)
{
    JTEXT_PRE(profile_ == JTextProfile::Full);
    JTEXT_PRE(section_open_);
    JTEXT_PRE(full_block_ != FullBlock::data);
    ensure_header();
    ensure_not_finalized();
    if (!out_) return;
    if (!body.empty() && body.back() == '\n') body.remove_suffix(1);
    *out_ << std::format("=== Template: {} ===\n[*", name);
    if (!comment.empty()) *out_ << " # " << comment;
    out_->put('\n');
    for (;;) {
        const auto nl = body.find('\n');
        const auto line = body.substr(0, nl);
        *out_ << "**";
        if (!line.empty()) *out_ << ' ' << line;
        out_->put('\n');
        if (nl == std::string_view::npos) break;
        body.remove_prefix(nl + 1);
    }
    *out_ << "*]\n";
}

void JTextWriter::begin_fields()
{
    JTEXT_PRE(profile_ == JTextProfile::Full);
    JTEXT_PRE(section_open_);
    JTEXT_PRE(full_block_ == FullBlock::none && !fields_written_);   // one Fields block, before Data
    ensure_header();
    ensure_not_finalized();
    if (!out_) return;
    *out_ << "=== Fields ===\n";
    full_block_ = FullBlock::fields;
    fields_written_ = true;
    record_lines_ = 0;   // field lines are not a record
}

void JTextWriter::end_fields()
{
    if (!out_ || full_block_ != FullBlock::fields) return;
    *out_ << "=== End Fields ===\n";
    full_block_ = FullBlock::none;
}

void JTextWriter::begin_data()
{
    JTEXT_PRE(profile_ == JTextProfile::Full);
    JTEXT_PRE(section_open_);
    JTEXT_PRE(full_block_ != FullBlock::data);
    ensure_header();
    ensure_not_finalized();
    if (!out_) return;
    end_fields();
    if (!fields_written_) *out_ << "=== Fields ===\n=== End Fields ===\n";
    fields_written_ = true;
    flush_pending_batch();
    *out_ << "=== Data ===\n";
    full_block_ = FullBlock::data;
    record_lines_ = 0;
}

void JTextWriter::begin_section(std::string_view name)
{
    ensure_header();
    ensure_not_finalized();
    if (!out_) return;

    flush_pending_batch();   // never buffer across section boundaries
    line_pad_width_ = 2;
    last_record_id_.reset(); // record ids are per section (per table)
    record_lines_ = 0;
    if (profile_ == JTextProfile::Full) {
        close_full_section();
        section_ = name;
        section_open_ = true;
        fields_written_ = false;
        *out_ << std::format("=== Section: {} ===\n", name);
        return;
    }
    if (section_open_) {
        write_section_closer(*out_, section_);
        out_->put('\n');
    }
    section_ = name;
    section_open_ = true;
    write_section_header(*out_, name);
    out_->put('\n');
}

// Formats one record (a compact row, or a multiline record) straight into the line
// buffer: the batch buffer when auto-batching, else the scratch string, then written.
template <class Row>
void JTextWriter::write_record(std::size_t number, const Row& row, std::string_view comment, char32_t sep,
                               char32_t bookend, bool multiline)
{
    count_record_line(number, row.size(), multiline);
    std::string& out = line_buffer();
    if (multiline) append_multiline_record(out, number, row, comment, sep, bookend, line_pad_width_);
    else append_row_line(out, number, row, comment, line_pad_width_, sep, bookend);
    commit_lines();
}

// An entry that passed its checks: its record id generated when it has none (the format
// chosen before stands, as it always has for entries), then written.
void JTextWriter::write_entry(const JTextEntry& entry, char32_t sep, char32_t bookend, bool multiline)
{
    if (record_id_missing(entry)) {
        const RecordIdText id = record_id_text(take_record_id());
        write_record(entry.number, with_record_id(entry.fields, id.view()), entry.comment, sep, bookend,
                     multiline);
        return;
    }
    write_record(entry.number, entry.fields, entry.comment, sep, bookend, multiline);
}

void JTextWriter::append_entry(const JTextEntry& entry)
{
    ensure_header();
    ensure_not_finalized();
    if (!out_) return;
    const RowFormat fmt = row_format(entry.delimiter, entry.level_sep, entry.fields, entry.comment);
    if (fmt.bad_field) {
        reject_row(fmt.bad_field, fmt.sep, field_text(entry.fields[fmt.bad_field - 1]));
        return;
    }
    if (fmt.bad_comment) {
        reject_comment(entry.comment);
        return;
    }
    write_entry(entry, fmt.sep, fmt.bookend, fmt.multiline);
}

void JTextWriter::append_entries(std::span<const JTextEntry> entries)
{
    ensure_header();
    ensure_not_finalized();
    if (!out_) return;
    // Scan the whole batch first. Under Terminate the process ends before any of it is
    // written; under Skip each bad row is reported and left out below.
    std::vector<RowFormat> formats;
    formats.reserve(entries.size());
    for (const auto& entry : entries) {
        formats.push_back(row_format(entry.delimiter, entry.level_sep, entry.fields, entry.comment));
        const auto& f = formats.back();
        if (bad_row_policy_ == BadRowPolicy::Terminate) {
            if (f.bad_field) reject_row(f.bad_field, f.sep, field_text(entry.fields[f.bad_field - 1]));
            if (f.bad_comment) reject_comment(entry.comment);
        }
    }
    for (std::size_t n = 0; n < entries.size(); ++n) {
        const auto& f = formats[n];
        if (f.bad_field) {
            reject_row(f.bad_field, f.sep, field_text(entries[n].fields[f.bad_field - 1]));
            continue;
        }
        if (f.bad_comment) {
            reject_comment(entries[n].comment);
            continue;
        }
        write_entry(entries[n], f.sep, f.bookend, f.multiline);
    }
}

void JTextWriter::append_entries(const std::vector<JTextEntry>& entries)
{
    append_entries(std::span<const JTextEntry>(entries));
}

// The one body of append_row and append_row_views (a vector of strings, or a span of
// views): the fields are only read here, never copied.
template <class Fields>
void JTextWriter::append_fields_row(std::size_t number, const Fields& fields, std::string_view comment,
                                    char32_t level_sep)
{
    ensure_header();
    ensure_not_finalized();
    if (!out_) return;
    const RowFormat fmt = row_format(0, level_sep, fields, comment);
    if (fmt.bad_field) {
        reject_row(fmt.bad_field, fmt.sep, text_at(fields, fmt.bad_field - 1));
        return;
    }
    if (fmt.bad_comment) {
        reject_comment(comment);
        return;
    }

    // Field-1 row: generate the record id when it is missing, else note it. A row is
    // formatted with its generated id, so an id that could change the format (see
    // record_id_may_change_format) has the row formatted again with it.
    if (number == 1 && (fields.empty() || fields[0].empty())) {
        const RecordIdText id = record_id_text(take_record_id());
        const auto row = with_record_id(fields, id.view());
        if (!record_id_may_change_format(id.view(), level_sep)) {
            write_record(number, row, comment, fmt.sep, fmt.bookend, fmt.multiline);
            return;
        }
        const RowFormat with_id = row_format(0, level_sep, row, comment);
        if (with_id.bad_field) {
            reject_row(with_id.bad_field, with_id.sep, text_at(row, with_id.bad_field - 1));
            return;
        }
        write_record(number, row, comment, with_id.sep, with_id.bookend, with_id.multiline);
        return;
    }
    if (number == 1) note_record_id(text_at(fields, 0));
    write_record(number, fields, comment, fmt.sep, fmt.bookend, fmt.multiline);
}

void JTextWriter::append_row(std::size_t number,
                             const std::vector<std::string>& fields,
                             std::string_view comment,
                             char32_t level_sep)
{
    append_fields_row(number, fields, comment, level_sep);
}

void JTextWriter::append_row_views(std::size_t number,
                                   std::span<const std::string_view> fields,
                                   std::string_view comment,
                                   char32_t level_sep)
{
    append_fields_row(number, fields, comment, level_sep);
}

void JTextWriter::end_record()
{
    ensure_not_finalized();
    if (!out_) return;
    if (record_lines_ > 0 && !(record_lines_ == 1 && record_is_row_)) write_lines("\n");
    record_lines_ = 0;
    record_is_row_ = false;
}

void JTextWriter::write_comment_line(std::string_view text)
{
    ensure_header();
    ensure_not_finalized();
    if (!out_) return;
    std::string lines;
    std::size_t start = 0;
    for (;;) {
        const auto end = text.find('\n', start);
        const auto one = text.substr(start, end == std::string_view::npos ? end : end - start);
        lines += one.empty() ? std::string{"//\n"} : std::format("// {}\n", one);
        if (end == std::string_view::npos) break;
        start = end + 1;
    }
    write_lines(lines);
}

void JTextWriter::count_record_line(std::size_t number, std::size_t field_count, bool multiline)
{
    record_is_row_ = record_lines_ == 0 && number == 1 && field_count > 1 && !multiline;
    record_lines_ += multiline ? 2 : 1;
}

void JTextWriter::write_lines(std::string_view text)
{
    line_buffer() += text;
    commit_lines();
}

std::string& JTextWriter::line_buffer()
{
    if (auto_batch_size_ > 0) return pending_batch_;
    scratch_.clear();
    return scratch_;
}

void JTextWriter::commit_lines()
{
    if (auto_batch_size_ == 0) {
        *out_ << scratch_;
        return;
    }
    if (++pending_count_ >= auto_batch_size_) flush_pending_batch();
}

void JTextWriter::finalize()
{
    if (finalized_ || !out_) return;

    flush_pending_batch();
    ensure_header();
    // Every block closes, like XML: what is open in the section, the section, then the file.
    if (profile_ == JTextProfile::Full) {
        close_full_section();
        *out_ << "=== End File ===\n";
        out_->flush();
        finalized_ = true;
        return;
    }
    if (section_open_) {
        write_section_closer(*out_, section_);
        section_open_ = false;
    }
    *out_ << "-- EOF --\n";
    out_->flush();
    finalized_ = true;
}

void JTextWriter::flush()
{
    if (out_ && !finalized_) {
        flush_pending_batch();
        out_->flush();
    }
}

void JTextWriter::set_auto_batch_size(std::size_t num_entries)
{
    if (finalized_) return;

    // Flush whatever is currently buffered before changing policy
    flush_pending_batch();

    auto_batch_size_ = num_entries;
}

void JTextWriter::reserve_batch_bytes(std::size_t bytes)
{
    pending_batch_.reserve(bytes);
    scratch_.reserve(bytes);
}

void JTextWriter::enable_high_throughput_batching()
{
    set_auto_batch_size(kDefaultHighThroughputBatchSize);
}

void JTextWriter::flush_pending_batch()
{
    if (!out_ || pending_count_ == 0) return;
    *out_ << pending_batch_;   // the whole batch in one write
    pending_batch_.clear();    // keeps its capacity for the next batch
    pending_count_ = 0;
}

void JTextWriter::ensure_header()
{
    if (!header_written_) {
        write_header();
    }
}

void JTextWriter::reject_row(std::size_t field, char32_t sep, std::string_view value)
{
    reject(std::format("field {} contains the separator '{}'", field, jtext::encode_utf8(sep)), value,
           "give this row a separator that is not in its data (level_sep)");
}

// A comment is one line (SPEC 3.2): written with a line break in it, the rest of the
// comment would read back as the next line of the file.
void JTextWriter::reject_comment(std::string_view comment)
{
    reject("its comment holds a line break", comment,
           "keep the comment to one line (a field may hold a multiline value; a comment may not)");
}

void JTextWriter::reject(std::string_view why, std::string_view value, std::string_view fix)
{
    constexpr std::size_t kShown = 80;
    const std::string shown = value.size() > kShown
        ? std::string(value.substr(0, kShown)) + "..." : std::string(value);
    const bool skip = bad_row_policy_ == BadRowPolicy::Skip;
    std::println(stderr, "jText {}: cannot write a row: {}", skip ? "WARNING" : "ERROR", why);
    std::println(stderr, "  file:    {}", !source_path_.empty() ? source_path_
                                         : !filename_.empty() ? filename_ : std::string("(stream)"));
    std::println(stderr, "  section: {}", section_.empty() ? "(none)" : section_);
    std::println(stderr, "  value:   \"{}\"", shown);
    std::println(stderr, "  fix:     {}", fix);
    if (skip) {
        ++skipped_rows_;
        std::println(stderr, "  policy:  Skip - row left out ({} skipped so far)", skipped_rows_);
        return;
    }
    std::println(stderr, "  policy:  Terminate - rows before this one are written; ending the process");
    std::fflush(stderr);
    flush_pending_batch();
    if (out_) out_->flush();
    std::terminate();
}

void JTextWriter::ensure_not_finalized()
{
    if (finalized_) {
        throw std::logic_error("JTextWriter: cannot write after finalize()");
    }
}


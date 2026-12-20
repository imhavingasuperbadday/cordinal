// Portable, lossless INI document and mutation-patch engine shared by Windows (UTF-16 sectioned
// settings.ini in app_ini.cpp) and Linux (UTF-8 flat/sectioned settings.ini in src/linux/settings.cpp).
//
// Keeps comments, blank lines, unknown sections, unknown keys, key order, and original line formatting
// intact. Mutations are also recorded in a compacted Patch so saving against a file that changed on
// disk (hand edits, Full vs. Lite, or another tool) merges only the keys this process actually changed
// instead of overwriting the file from a stale snapshot.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ini {

namespace detail {

template <typename Char>
constexpr Char AsciiLower(Char c) {
    return (c >= Char('A') && c <= Char('Z')) ? Char(c + (Char('a') - Char('A'))) : c;
}

template <typename Char>
bool SameName(std::basic_string_view<Char> a, std::basic_string_view<Char> b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (AsciiLower(a[i]) != AsciiLower(b[i])) return false;
    return true;
}

template <typename Char>
std::basic_string_view<Char> Trim(std::basic_string_view<Char> s) {
    while (!s.empty() && (s.front() == Char(' ') || s.front() == Char('\t'))) s.remove_prefix(1);
    while (!s.empty() && (s.back() == Char(' ') || s.back() == Char('\t') || s.back() == Char('\r')))
        s.remove_suffix(1);
    return s;
}

// "key = value" -> key and value, trimmed. A line without '=' is a key with no value.
template <typename Char>
bool SplitLine(std::basic_string_view<Char> line, std::basic_string_view<Char>& key,
               std::basic_string_view<Char>& value) {
    size_t eq = line.find(Char('='));
    key = Trim(line.substr(0, eq));
    value = eq == std::basic_string_view<Char>::npos ? std::basic_string_view<Char>{} : Trim(line.substr(eq + 1));
    return eq != std::basic_string_view<Char>::npos;
}

template <typename Char>
std::basic_string_view<Char> Unquote(std::basic_string_view<Char> v) {
    if (v.size() >= 2 && (v.front() == Char('"') || v.front() == Char('\'')) && v.back() == v.front())
        v = v.substr(1, v.size() - 2);
    return v;
}

template <typename Char>
bool IsCommentLine(std::basic_string_view<Char> trimmed) {
    return !trimmed.empty() && (trimmed.front() == Char(';') || trimmed.front() == Char('#'));
}

}  // namespace detail

// FNV-1a content fingerprint mixed with byte length so same-length edits within one file-clock tick
// are still detected.
inline uint64_t Fingerprint(std::string_view bytes) {
    uint64_t hash = 14695981039346656037ull;
    for (char c : bytes) hash = (hash ^ (uint8_t)c) * 1099511628211ull;
    return hash ^ bytes.size();
}

template <typename Char>
struct Doc {
    using String = std::basic_string<Char>;
    using View = std::basic_string_view<Char>;

    struct Section {
        String name;                // empty for lines above the first [header]
        bool header = false;        // false only for the unsectioned preamble
        std::vector<String> lines;  // raw lines as read or written
        String rawHeader;           // the original header line (indent/comment preserved) when known
    };

    std::vector<Section> sections;
    bool sectioned = true;

    // Parses text into sections and raw lines. When `withSections` is false (Linux flat key=value),
    // lines starting with '[' are kept as ordinary lines in the preamble rather than headers.
    void Parse(View text, bool withSections = true) {
        sectioned = withSections;
        sections.assign(1, Section{});
        size_t start = 0;
        while (start < text.size()) {
            size_t end = text.find(Char('\n'), start);
            if (end == View::npos) end = text.size();
            View line(text.data() + start, end - start);
            if (!line.empty() && line.back() == Char('\r')) line.remove_suffix(1);
            start = end + 1;
            View trimmed = detail::Trim(line);
            if (withSections && !trimmed.empty() && trimmed.front() == Char('[')) {
                trimmed.remove_prefix(1);
                Section s;
                s.name = String(detail::Trim(trimmed.substr(0, trimmed.find(Char(']')))));
                s.header = true;
                s.rawHeader = String(line);
                sections.push_back(std::move(s));
            } else {
                sections.back().lines.emplace_back(line);
            }
        }
        if (sections.size() > 1 && sections.front().lines.empty()) sections.erase(sections.begin());
        else if (sections.size() == 1 && sections.front().lines.empty()) sections.clear();
    }

    String Serialize(View eol) const {
        String text;
        for (const Section& s : sections) {
            if (s.header) {
                if (!s.rawHeader.empty()) {
                    text.append(s.rawHeader);
                } else {
                    text.push_back(Char('['));
                    text.append(s.name);
                    text.push_back(Char(']'));
                }
                text.append(eol);
            }
            for (const String& line : s.lines) {
                text.append(line);
                text.append(eol);
            }
        }
        return text;
    }

    Section* FindSection(View name) {
        if (name.empty()) {
            for (Section& s : sections)
                if (!s.header) return &s;
            return nullptr;
        }
        for (Section& s : sections)
            if (s.header && detail::SameName(View(s.name), name)) return &s;
        return nullptr;
    }

    const Section* FindSection(View name) const {
        return const_cast<Doc*>(this)->FindSection(name);
    }

    static String* FindLine(Section& s, View key) {
        for (String& line : s.lines) {
            View trimmed = detail::Trim(View(line));
            if (detail::IsCommentLine(trimmed)) continue;
            View k, v;
            detail::SplitLine(View(line), k, v);
            if (!k.empty() && detail::SameName(k, key)) return &line;
        }
        return nullptr;
    }

    static const String* FindLine(const Section& s, View key) {
        return FindLine(const_cast<Section&>(s), key);
    }

    bool HasKey(View section, View key) const {
        const Section* s = FindSection(section);
        return s && FindLine(*s, key) != nullptr;
    }

    // Lookup matching the Win32 profile API: case-insensitive, first duplicate wins, trimmed and
    // stripped of one pair of enclosing quotes.
    bool Lookup(View section, View key, String& out) const {
        const Section* s = FindSection(section);
        const String* line = s ? FindLine(*s, key) : nullptr;
        if (!line) return false;
        View k, v;
        detail::SplitLine(View(*line), k, v);
        out = String(detail::Unquote(v));
        return true;
    }

    // Sets `key` in `section` to `value`. Returns false if the key already holds that exact value
    // (preserving existing key casing and surrounding whitespace without dirtying the document).
    bool Set(View section, View key, View value) {
        Section* s = FindSection(section);
        if (!s) {
            if (section.empty()) {
                sections.insert(sections.begin(), Section{});
                s = &sections.front();
            } else {
                Section added;
                added.name = String(section);
                added.header = true;
                sections.push_back(std::move(added));
                s = &sections.back();
            }
        }
        String line;
        line.reserve(key.size() + 1 + value.size());
        line.append(key);
        line.push_back(Char('='));
        for (Char c : value) line.push_back((c == Char('\r') || c == Char('\n')) ? Char(' ') : c);
        if (String* old = FindLine(*s, key)) {
            if (*old == line) return false;
            View k, v;
            if (sectioned && detail::SplitLine(View(*old), k, v) &&
                detail::Unquote(v) == detail::Unquote(detail::Trim(value)))
                return false;
            *old = std::move(line);
            return true;
        }
        // Insert before trailing blank lines so spacing between sections stays intact.
        size_t at = s->lines.size();
        while (at && detail::Trim(View(s->lines[at - 1])).empty()) --at;
        s->lines.insert(s->lines.begin() + at, std::move(line));
        return true;
    }

    bool DeleteKey(View section, View key) {
        Section* s = FindSection(section);
        if (!s) return false;
        bool removed = false;
        for (size_t i = 0; i < s->lines.size();) {
            View trimmed = detail::Trim(View(s->lines[i]));
            View k, v;
            if (!detail::IsCommentLine(trimmed) && detail::SplitLine(View(s->lines[i]), k, v) && !k.empty() &&
                detail::SameName(k, key)) {
                s->lines.erase(s->lines.begin() + (ptrdiff_t)i);
                removed = true;
            } else {
                ++i;
            }
        }
        return removed;
    }

    bool DeleteSection(View section) {
        bool removed = false;
        for (size_t i = 0; i < sections.size();) {
            const bool match = section.empty() ? !sections[i].header
                                               : (sections[i].header && detail::SameName(View(sections[i].name), section));
            if (match) {
                sections.erase(sections.begin() + (ptrdiff_t)i);
                removed = true;
            } else {
                ++i;
            }
        }
        return removed;
    }

    std::vector<std::pair<String, String>> Entries(View section) const {
        std::vector<std::pair<String, String>> out;
        if (const Section* s = FindSection(section)) {
            for (const String& line : s->lines) {
                View trimmed = detail::Trim(View(line));
                if (detail::IsCommentLine(trimmed)) continue;
                View k, v;
                if (detail::SplitLine(View(line), k, v) && !k.empty())
                    out.emplace_back(String(k), String(v));
            }
        }
        return out;
    }

    bool ReplaceSection(View section, const std::vector<std::pair<String, String>>& entries) {
        if (entries.empty()) return DeleteSection(section);
        Section* s = FindSection(section);
        if (s) {
            auto current = Entries(section);
            if (current.size() == entries.size()) {
                bool same = true;
                for (size_t i = 0; i < entries.size(); ++i) {
                    if (current[i].first != entries[i].first || current[i].second != entries[i].second) {
                        same = false;
                        break;
                    }
                }
                if (same) return false;
            }
        } else {
            if (section.empty()) {
                sections.insert(sections.begin(), Section{});
                s = &sections.front();
            } else {
                Section added;
                added.name = String(section);
                added.header = true;
                sections.push_back(std::move(added));
                s = &sections.back();
            }
        }
        s->lines.clear();
        s->lines.reserve(entries.size());
        for (const auto& [k, v] : entries) {
            String line;
            line.reserve(k.size() + 1 + v.size());
            line.append(k);
            line.push_back(Char('='));
            line.append(v);
            s->lines.push_back(std::move(line));
        }
        return true;
    }

    std::vector<String> SectionNames() const {
        std::vector<String> names;
        for (const Section& s : sections)
            if (s.header) names.push_back(s.name);
        return names;
    }
};

// Compacted list of mutations made since the last disk sync. Replaying a Patch onto a freshly
// parsed disk file merges our changes with any external edits made to other keys or sections.
template <typename Char>
struct Patch {
    using String = std::basic_string<Char>;
    using View = std::basic_string_view<Char>;

    enum class Kind : uint8_t { SetKey, DeleteKey, DeleteSection, ReplaceSection };
    struct Op {
        Kind kind;
        uint64_t seq = 0;
        String section;
        String key;
        String value;
        std::vector<std::pair<String, String>> entries;
    };

    std::vector<Op> ops;

    bool Empty() const { return ops.empty(); }
    void Clear() { ops.clear(); }

    void DropUpTo(uint64_t seq) {
        for (size_t i = 0; i < ops.size();) {
            if (ops[i].seq <= seq) ops.erase(ops.begin() + i);
            else ++i;
        }
    }

    void RecordSet(View section, View key, View value, uint64_t seq = 0) {
        for (auto it = ops.rbegin(); it != ops.rend(); ++it) {
            if (!detail::SameName(View(it->section), section)) continue;
            if (it->kind == Kind::DeleteSection || it->kind == Kind::ReplaceSection) break;
            if ((it->kind == Kind::SetKey || it->kind == Kind::DeleteKey) &&
                detail::SameName(View(it->key), key)) {
                it->kind = Kind::SetKey;
                it->seq = seq;
                it->key = String(key);
                it->value = String(value);
                return;
            }
        }
        ops.push_back(Op{Kind::SetKey, seq, String(section), String(key), String(value), {}});
    }

    void RecordDeleteKey(View section, View key, uint64_t seq = 0) {
        for (auto it = ops.rbegin(); it != ops.rend(); ++it) {
            if (!detail::SameName(View(it->section), section)) continue;
            if (it->kind == Kind::DeleteSection || it->kind == Kind::ReplaceSection) break;
            if ((it->kind == Kind::SetKey || it->kind == Kind::DeleteKey) &&
                detail::SameName(View(it->key), key)) {
                it->kind = Kind::DeleteKey;
                it->seq = seq;
                it->value.clear();
                return;
            }
        }
        ops.push_back(Op{Kind::DeleteKey, seq, String(section), String(key), {}, {}});
    }

    void RecordDeleteSection(View section, uint64_t seq = 0) {
        DropSectionOps(section);
        ops.push_back(Op{Kind::DeleteSection, seq, String(section), {}, {}, {}});
    }

    void RecordReplaceSection(View section, const std::vector<std::pair<String, String>>& entries, uint64_t seq = 0) {
        if (entries.empty()) return RecordDeleteSection(section, seq);
        DropSectionOps(section);
        ops.push_back(Op{Kind::ReplaceSection, seq, String(section), {}, {}, entries});
    }

    void Apply(Doc<Char>& doc) const {
        for (const Op& op : ops) {
            switch (op.kind) {
                case Kind::SetKey: doc.Set(op.section, op.key, op.value); break;
                case Kind::DeleteKey: doc.DeleteKey(op.section, op.key); break;
                case Kind::DeleteSection: doc.DeleteSection(op.section); break;
                case Kind::ReplaceSection: doc.ReplaceSection(op.section, op.entries); break;
            }
        }
    }

private:
    void DropSectionOps(View section) {
        for (size_t i = 0; i < ops.size();) {
            if (detail::SameName(View(ops[i].section), section)) ops.erase(ops.begin() + i);
            else ++i;
        }
    }
};

}  // namespace ini

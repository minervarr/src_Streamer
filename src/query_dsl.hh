#pragma once
// Search box language. Shared by the GUI and anything else that wants to understand what a person typed.
//
// The goal is that nobody has to learn it: plain words just search, and the rest is understood the way it is said.
//
//   miles davis kind of blue            plain words: every word must appear in the title, artist or album
//   artist:Miles Davis year:1959        a value runs until the next field, so no quotes for names with spaces
//   "Kind of Blue"                      quotes are only needed to force an exact phrase
//   Jay-Z   AC/DC   P!nk   Guns N' Roses   punctuation inside names is part of the name
//   luisa sonza                         accents and case never matter (also ł ø š ß æ œ ...)
//   daft punk más de 3 min              durations are said in units: 3m, 3 min, 3 minutos, 1h30m, 1.5 h, 3:30
//   daft punk menos de 90 segundos      more than / over / más de / mayor que, less than / under / menos de
//   entre 3 y 5 min                     between 3 and 5 min        (also: entre 2000 y 2010)
//   3 min                               "about 3 minutes" (±10%, at least ±15 s)
//   desde 2010  hasta 2015  antes de 2000  después de 1990  since / until / before / after
//   hires   explicit   -explicit        flags; a leading minus (or not / no) excludes
//
// Everything has an explicit form too: fields artist, title, album, genre, label, country, type, year, duration,
// hires, explicit (Spanish names work); operators ':' (contains; about, for a duration with a unit) '=' (exact)
// '>' '<' '>=' '<=' and ranges 2000-2010, 2000..2010, 3m-5m; boolean AND (implicit, y, and, &&), OR (o, or, ||),
// NOT (not, !, a leading '-'), parentheses.
//
// Whatever the parser decided is shown back by Describe(), so a wrong reading is visible at once. A word followed by
// ':' that is not a field ("Star Wars: A New Hope") is plain text. Quote a phrase to stop any reading of it.

#include <memory>
#include <string>
#include <vector>

namespace query_dsl {

enum class NodeKind { And, Or, Not, Filter, Term };

struct FilterNode {
    std::string field;   // artist, title, album, genre, year, duration, type, hires, label, country, explicit
    std::string op;      // ":" | "=" | ">" | "<" | ">=" | "<=" | "-" (range)
    std::string value;
    std::string value2;  // only for a range
};

// Fields matched against: the GUI's SearchController fills one of these per result row.
struct SearchResult {
    std::string id, title, artist, album, type;
    std::string genre, label, country, date;
    int  year     = 0;
    int  duration = 0;
    int  tracks   = 0;   // tracks of an album or playlist (1 for a track, 0 unknown)
    bool hires    = false;
    bool explicit_ = false;
};

struct QueryNode {
    NodeKind kind = NodeKind::Term;
    std::string term;         // bare keyword
    FilterNode  filter;
    std::unique_ptr<QueryNode> left, right;
};

// Parse a UTF-8 query. Never throws, never null; empty or meaningless input gives Term("").
QueryNode Parse(const std::string& input);

bool Match(const QueryNode& node, const SearchResult& r);

// The texts to send to the remote API: one per top-level OR branch (at most 4), each made of every artist/title/album
// value and plain word of that branch, so the server sees "miles davis kind of blue" and not just "miles". Empty when
// the query holds no text to search for (only filters such as a duration).
std::vector<std::string> ExtractSearchTerms(const QueryNode& node);

// The first of ExtractSearchTerms, or "".
std::string ExtractBaseTerm(const QueryNode& node);

// A type: filter if present ("album"/"track"/"artist"/"playlist"/"all"), "" if none.
std::string ExtractTypeHint(const QueryNode& node);

// A country: filter if present (a code such as "NZ", or "all"). It routes: it decides which account(s) are asked.
std::string ExtractCountryHint(const QueryNode& node);

// Higher = better match, to order the rows that passed Match().
int Score(const QueryNode& node, const SearchResult& r);

// One line saying how the query was understood, e.g.  "miles davis" · duration >= 3:00 · year >= 2010 · hi-res
// Empty for an empty query.
std::string Describe(const QueryNode& node);

} // namespace query_dsl

// =====================================================================
//  OpenFlights Air Travel Database - C++ Web Front End
//  CIS 22C Extra Credit Project - Selene Cortes (De Anza ID 20392607)
//
//  Single-file C++17 web server (no external libraries).
//  Loads airlines.dat, airports.dat, routes.dat from ./data and serves
//  a browser UI + JSON API on port 8080 (or $PORT if set).
//
//  Build:  make            (or: clang++ -std=c++17 -O2 -pthread main.cpp -o airtravel)
//  Run:    ./airtravel     then open http://localhost:8080
// =====================================================================

#include <algorithm>
#include <cctype>
#include <cmath>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

// ---------------------------------------------------------------------
//  Student info (shown by "Get ID")
// ---------------------------------------------------------------------
static const char* STUDENT_NAME = "Selene Cortes";
static const char* STUDENT_ID   = "20392607";

// ---------------------------------------------------------------------
//  Entities
// ---------------------------------------------------------------------
struct Airline {
    int id = -1;                       // internal OpenFlights ID (never shown as a lookup key)
    std::string name, alias, iata, icao, callsign, country, active;
};

struct Airport {
    int id = -1;                       // internal OpenFlights ID
    std::string name, city, country, iata, icao;
    double latitude = 0, longitude = 0;
    std::string altitude, timezone, dst, tz, type, source;
};

struct Route {
    std::string airlineCode, srcCode, dstCode, codeshare, equipment;
    int stops = 0;
    int airline = -1;                  // index into airlines vector (-1 = unknown)
    int src = -1;                      // index into airports vector
    int dst = -1;                      // index into airports vector
};

// ---------------------------------------------------------------------
//  The database: collections + indexes
// ---------------------------------------------------------------------
struct Database {
    std::vector<Airline> airlines;
    std::vector<Airport> airports;
    std::vector<Route>   routes;

    // OpenFlights ID -> position in vector
    std::unordered_map<int, int> airlineById, airportById;

    // IATA code -> positions (airline IATA codes are not unique in the data)
    std::unordered_map<std::string, std::vector<int>> airlinesByIata;
    std::unordered_map<std::string, int>              airportByIata;

    // adjacency lists: entity position -> route positions touching it
    std::vector<std::vector<int>> routesOfAirline;
    std::vector<std::vector<int>> routesOfAirport;

    // pre-sorted reports (computed once at load time)
    std::vector<int> airlinesSortedByIata, airportsSortedByIata;
};

static Database DB;
static std::string DATA_DIR = "data";

// ---------------------------------------------------------------------
//  Helpers
// ---------------------------------------------------------------------
static std::string clean(const std::string& s) { return s == "\\N" ? "" : s; }

static std::string upper(std::string s) {
    for (char& c : s) c = (char)std::toupper((unsigned char)c);
    return s;
}

static std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

static int toInt(const std::string& s, int def = -1) {
    if (s.empty() || s == "\\N") return def;
    char* end = nullptr;
    long v = std::strtol(s.c_str(), &end, 10);
    return (end && *end == '\0') ? (int)v : def;
}

static double toDouble(const std::string& s) {
    if (s.empty() || s == "\\N") return 0;
    return std::strtod(s.c_str(), nullptr);
}

// CSV line parser: handles "quoted, fields" and "" escapes
static std::vector<std::string> parseCsv(const std::string& line) {
    std::vector<std::string> out;
    std::string cur;
    bool inQ = false;
    for (size_t i = 0; i < line.size(); ++i) {
        char c = line[i];
        if (inQ) {
            if (c == '"') {
                if (i + 1 < line.size() && line[i + 1] == '"') { cur += '"'; ++i; }
                else inQ = false;
            } else cur += c;
        } else {
            if (c == '"') inQ = true;
            else if (c == ',') { out.push_back(cur); cur.clear(); }
            else if (c != '\r' && c != '\n') cur += c;
        }
    }
    out.push_back(cur);
    return out;
}

static std::string jsonEscape(const std::string& s) {
    std::string o;
    o.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"':  o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n";  break;
            case '\r': o += "\\r";  break;
            case '\t': o += "\\t";  break;
            default:
                if (c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); o += b; }
                else o += (char)c;
        }
    }
    return o;
}

static std::string q(const std::string& s) { return "\"" + jsonEscape(s) + "\""; }

static std::string fmtDouble(double d) {
    std::ostringstream os;
    os.precision(10);
    os << d;
    return os.str();
}

// ---------------------------------------------------------------------
//  Loading
// ---------------------------------------------------------------------
static bool openData(const std::string& file, std::ifstream& in) {
    std::string path = DATA_DIR + "/" + file;
    in.open(path);
    if (!in) { std::cerr << "ERROR: cannot open " << path << "\n"; return false; }
    return true;
}

static bool loadAirlines() {
    std::ifstream in;
    if (!openData("airlines.dat", in)) return false;
    std::string line;
    while (std::getline(in, line)) {
        auto f = parseCsv(line);
        if (f.size() < 8) continue;
        Airline a;
        a.id = toInt(f[0]);
        if (a.id < 0) continue;                 // skips the "-1 Unknown" placeholder row
        a.name = clean(f[1]); a.alias = clean(f[2]); a.iata = upper(trim(clean(f[3])));
        a.icao = clean(f[4]); a.callsign = clean(f[5]); a.country = clean(f[6]);
        a.active = clean(f[7]);
        if (a.iata == "-") a.iata = "";
        int pos = (int)DB.airlines.size();
        DB.airlineById[a.id] = pos;
        if (!a.iata.empty()) DB.airlinesByIata[a.iata].push_back(pos);
        DB.airlines.push_back(a);
    }
    return true;
}

static bool loadAirports() {
    std::ifstream in;
    if (!openData("airports.dat", in)) return false;
    std::string line;
    while (std::getline(in, line)) {
        auto f = parseCsv(line);
        if (f.size() < 12) continue;
        Airport a;
        a.id = toInt(f[0]);
        if (a.id < 0) continue;
        a.name = clean(f[1]); a.city = clean(f[2]); a.country = clean(f[3]);
        a.iata = upper(trim(clean(f[4]))); a.icao = clean(f[5]);
        a.latitude = toDouble(f[6]); a.longitude = toDouble(f[7]);
        a.altitude = clean(f[8]); a.timezone = clean(f[9]); a.dst = clean(f[10]);
        a.tz = clean(f[11]);
        if (f.size() > 12) a.type = clean(f[12]);
        if (f.size() > 13) a.source = clean(f[13]);
        int pos = (int)DB.airports.size();
        DB.airportById[a.id] = pos;
        if (!a.iata.empty() && !DB.airportByIata.count(a.iata)) DB.airportByIata[a.iata] = pos;
        DB.airports.push_back(a);
    }
    return true;
}

// When an airline code maps to several airlines, prefer the active one
static int resolveAirlineCode(const std::string& code) {
    auto it = DB.airlinesByIata.find(upper(code));
    if (it == DB.airlinesByIata.end()) return -1;
    for (int p : it->second) if (DB.airlines[p].active == "Y") return p;
    return it->second.front();
}

static bool loadRoutes() {
    std::ifstream in;
    if (!openData("routes.dat", in)) return false;
    std::string line;
    while (std::getline(in, line)) {
        auto f = parseCsv(line);
        if (f.size() < 8) continue;
        Route r;
        r.airlineCode = clean(f[0]);
        r.srcCode = clean(f[2]);
        r.dstCode = clean(f[4]);
        r.codeshare = clean(f[6]);
        r.stops = toInt(f[7], 0);
        if (f.size() > 8) r.equipment = clean(f[8]);

        // link by numeric OpenFlights ID; fall back to the code if the ID is missing
        int aid = toInt(f[1]);
        auto ai = DB.airlineById.find(aid);
        r.airline = (ai != DB.airlineById.end()) ? ai->second : resolveAirlineCode(r.airlineCode);

        auto si = DB.airportById.find(toInt(f[3]));
        if (si != DB.airportById.end()) r.src = si->second;
        else if (DB.airportByIata.count(upper(r.srcCode))) r.src = DB.airportByIata[upper(r.srcCode)];

        auto di = DB.airportById.find(toInt(f[5]));
        if (di != DB.airportById.end()) r.dst = di->second;
        else if (DB.airportByIata.count(upper(r.dstCode))) r.dst = DB.airportByIata[upper(r.dstCode)];

        DB.routes.push_back(r);
    }
    return true;
}

static void buildIndexes() {
    DB.routesOfAirline.assign(DB.airlines.size(), {});
    DB.routesOfAirport.assign(DB.airports.size(), {});
    for (int i = 0; i < (int)DB.routes.size(); ++i) {
        const Route& r = DB.routes[i];
        if (r.airline >= 0) DB.routesOfAirline[r.airline].push_back(i);
        if (r.src >= 0) DB.routesOfAirport[r.src].push_back(i);
        if (r.dst >= 0 && r.dst != r.src) DB.routesOfAirport[r.dst].push_back(i);
    }

    for (int i = 0; i < (int)DB.airlines.size(); ++i)
        if (!DB.airlines[i].iata.empty()) DB.airlinesSortedByIata.push_back(i);
    std::stable_sort(DB.airlinesSortedByIata.begin(), DB.airlinesSortedByIata.end(),
        [](int a, int b) {
            const Airline &x = DB.airlines[a], &y = DB.airlines[b];
            return x.iata != y.iata ? x.iata < y.iata : x.name < y.name;
        });

    for (int i = 0; i < (int)DB.airports.size(); ++i)
        if (!DB.airports[i].iata.empty()) DB.airportsSortedByIata.push_back(i);
    std::stable_sort(DB.airportsSortedByIata.begin(), DB.airportsSortedByIata.end(),
        [](int a, int b) { return DB.airports[a].iata < DB.airports[b].iata; });
}

// ---------------------------------------------------------------------
//  JSON serializers
// ---------------------------------------------------------------------
static std::string airlineJson(const Airline& a) {
    return "{\"name\":" + q(a.name) + ",\"alias\":" + q(a.alias) + ",\"iata\":" + q(a.iata) +
           ",\"icao\":" + q(a.icao) + ",\"callsign\":" + q(a.callsign) +
           ",\"country\":" + q(a.country) + ",\"active\":" + q(a.active) + "}";
}

static std::string airportFields(const Airport& a) {
    return "\"name\":" + q(a.name) + ",\"city\":" + q(a.city) + ",\"country\":" + q(a.country) +
           ",\"iata\":" + q(a.iata) + ",\"icao\":" + q(a.icao) +
           ",\"latitude\":" + fmtDouble(a.latitude) + ",\"longitude\":" + fmtDouble(a.longitude) +
           ",\"altitude\":" + q(a.altitude) + ",\"timezone\":" + q(a.timezone) +
           ",\"dst\":" + q(a.dst) + ",\"tz\":" + q(a.tz) + ",\"type\":" + q(a.type) +
           ",\"source\":" + q(a.source);
}

static std::string airportJson(const Airport& a) { return "{" + airportFields(a) + "}"; }

static std::string err(const std::string& msg) { return "{\"error\":" + q(msg) + "}"; }

// Pick the airline for a user-entered IATA code: the match with the most routes
static int findAirline(const std::string& code) {
    auto it = DB.airlinesByIata.find(upper(trim(code)));
    if (it == DB.airlinesByIata.end()) return -1;
    int best = it->second.front();
    for (int p : it->second)
        if (DB.routesOfAirline[p].size() > DB.routesOfAirline[best].size()) best = p;
    return best;
}

static int findAirport(const std::string& code) {
    auto it = DB.airportByIata.find(upper(trim(code)));
    return it == DB.airportByIata.end() ? -1 : it->second;
}

// ---------------------------------------------------------------------
//  API handlers (each returns a JSON body + sets status)
// ---------------------------------------------------------------------

// 1.1  Airline by IATA (returns every airline sharing that code; primary first)
static std::string apiAirline(const std::string& code, int& status) {
    int best = findAirline(code);
    if (best < 0) { status = 404; return err("No airline with IATA code '" + upper(code) + "'"); }
    std::string out = "{\"airline\":" + airlineJson(DB.airlines[best]) + ",\"others\":[";
    bool first = true;
    for (int p : DB.airlinesByIata[upper(trim(code))]) {
        if (p == best) continue;
        if (!first) out += ",";
        out += airlineJson(DB.airlines[p]);
        first = false;
    }
    return out + "]}";
}

// 1.2  Airport by IATA
static std::string apiAirport(const std::string& code, int& status) {
    int p = findAirport(code);
    if (p < 0) { status = 404; return err("No airport with IATA code '" + upper(code) + "'"); }
    return "{\"airport\":" + airportJson(DB.airports[p]) + "}";
}

// 2.1a  Airline -> airports it serves, ordered by # routes touching each airport
static std::string apiAirlineAirports(const std::string& code, int& status) {
    int al = findAirline(code);
    if (al < 0) { status = 404; return err("No airline with IATA code '" + upper(code) + "'"); }
    std::unordered_map<int, int> count;              // airport position -> # routes
    for (int ri : DB.routesOfAirline[al]) {
        const Route& r = DB.routes[ri];
        if (r.src >= 0) count[r.src]++;
        if (r.dst >= 0 && r.dst != r.src) count[r.dst]++;
    }
    std::vector<std::pair<int, int>> rows(count.begin(), count.end());
    std::sort(rows.begin(), rows.end(), [](const std::pair<int,int>& a, const std::pair<int,int>& b) {
        if (a.second != b.second) return a.second > b.second;
        return DB.airports[a.first].iata < DB.airports[b.first].iata;
    });
    std::string out = "{\"airline\":" + airlineJson(DB.airlines[al]) +
                      ",\"totalRoutes\":" + std::to_string(DB.routesOfAirline[al].size()) + ",\"rows\":[";
    for (size_t i = 0; i < rows.size(); ++i) {
        if (i) out += ",";
        out += "{\"routes\":" + std::to_string(rows[i].second) + "," + airportFields(DB.airports[rows[i].first]) + "}";
    }
    return out + "]}";
}

// 2.1b  Airport -> airlines that use it, ordered by # routes to/from it
static std::string apiAirportAirlines(const std::string& code, int& status) {
    int ap = findAirport(code);
    if (ap < 0) { status = 404; return err("No airport with IATA code '" + upper(code) + "'"); }
    std::unordered_map<int, int> count;              // airline position -> # routes
    for (int ri : DB.routesOfAirport[ap]) {
        const Route& r = DB.routes[ri];
        if (r.airline >= 0) count[r.airline]++;
    }
    std::vector<std::pair<int, int>> rows(count.begin(), count.end());
    std::sort(rows.begin(), rows.end(), [](const std::pair<int,int>& a, const std::pair<int,int>& b) {
        if (a.second != b.second) return a.second > b.second;
        return DB.airlines[a.first].iata < DB.airlines[b.first].iata;
    });
    std::string out = "{\"airport\":" + airportJson(DB.airports[ap]) + ",\"rows\":[";
    for (size_t i = 0; i < rows.size(); ++i) {
        if (i) out += ",";
        std::string a = airlineJson(DB.airlines[rows[i].first]);
        out += "{\"routes\":" + std::to_string(rows[i].second) + "," + a.substr(1);   // merge objects
    }
    return out + "]}";
}

// 2.2a / 2.2b  Full lists ordered by IATA
static std::string apiAllAirlines() {
    std::string out = "{\"rows\":[";
    for (size_t i = 0; i < DB.airlinesSortedByIata.size(); ++i) {
        if (i) out += ",";
        out += airlineJson(DB.airlines[DB.airlinesSortedByIata[i]]);
    }
    return out + "]}";
}

// ---------------------------------------------------------------------
//  Extension IV.2: One-hop report  (S -> X -> D, both legs nonstop)
// ---------------------------------------------------------------------
static double milesBetween(const Airport& a, const Airport& b) {
    const double R = 3958.8, rad = 3.14159265358979323846 / 180.0;   // Earth radius in miles
    double dLat = (b.latitude - a.latitude) * rad, dLon = (b.longitude - a.longitude) * rad;
    double h = std::sin(dLat / 2) * std::sin(dLat / 2) +
               std::cos(a.latitude * rad) * std::cos(b.latitude * rad) * std::sin(dLon / 2) * std::sin(dLon / 2);
    return 2 * R * std::asin(std::sqrt(h));                            // haversine formula
}

static void airlineOf(const Route& r, std::string& code, std::string& name) {
    if (r.airline >= 0) {
        const Airline& a = DB.airlines[r.airline];
        code = a.iata.empty() ? r.airlineCode : a.iata;
        name = a.name;
    } else { code = r.airlineCode; name = ""; }
}

static std::string apiOneHop(const std::string& from, const std::string& to, int& status, size_t LIMIT = 1500) {
    int s = findAirport(from), d = findAirport(to);
    if (s < 0) { status = 404; return err("No airport with IATA code '" + upper(from) + "'"); }
    if (d < 0) { status = 404; return err("No airport with IATA code '" + upper(to) + "'"); }
    if (s == d) { status = 400; return err("Pick two different airports"); }

    // Walk the graph from both ends: routes arriving at D, grouped by the airport they leave from (X)
    std::unordered_map<int, std::vector<int>> intoD;
    for (int ri : DB.routesOfAirport[d]) {
        const Route& r = DB.routes[ri];
        if (r.dst == d && r.src >= 0 && r.src != s && r.stops == 0) intoD[r.src].push_back(ri);
    }
    bool direct = false;
    std::vector<std::string> directAirlines;
    struct Pair { int r1, r2, x; double m1, m2; };
    std::vector<Pair> pairs;
    std::unordered_map<int, int> hubCount;
    for (int ri : DB.routesOfAirport[s]) {
        const Route& r = DB.routes[ri];
        if (r.src != s || r.stops != 0 || r.dst < 0) continue;
        if (r.dst == d) {
            direct = true;
            std::string c, n; airlineOf(r, c, n);
            if (std::find(directAirlines.begin(), directAirlines.end(), c) == directAirlines.end()) directAirlines.push_back(c);
            continue;
        }
        auto it = intoD.find(r.dst);
        if (it == intoD.end()) continue;
        double m1 = milesBetween(DB.airports[s], DB.airports[r.dst]);
        double m2 = milesBetween(DB.airports[r.dst], DB.airports[d]);
        for (int r2 : it->second) { pairs.push_back({ri, r2, r.dst, m1, m2}); hubCount[r.dst]++; }
    }
    std::sort(pairs.begin(), pairs.end(), [](const Pair& a, const Pair& b) {
        double ta = a.m1 + a.m2, tb = b.m1 + b.m2;
        if (ta != tb) return ta < tb;
        if (a.x != b.x) return DB.airports[a.x].iata < DB.airports[b.x].iata;
        return DB.routes[a.r1].airlineCode < DB.routes[b.r1].airlineCode;
    });

    std::vector<std::pair<int, int>> hubs(hubCount.begin(), hubCount.end());
    std::sort(hubs.begin(), hubs.end(), [&](const std::pair<int,int>& a, const std::pair<int,int>& b) {
        if (a.second != b.second) return a.second > b.second;
        return milesBetween(DB.airports[s], DB.airports[a.first]) + milesBetween(DB.airports[a.first], DB.airports[d]) <
               milesBetween(DB.airports[s], DB.airports[b.first]) + milesBetween(DB.airports[b.first], DB.airports[d]);
    });
    if (hubs.size() > 5) hubs.resize(5);

    std::string out = "{\"src\":" + airportJson(DB.airports[s]) + ",\"dst\":" + airportJson(DB.airports[d]) +
        ",\"directExists\":" + (direct ? "true" : "false") +
        ",\"directMiles\":" + std::to_string((long)std::lround(milesBetween(DB.airports[s], DB.airports[d]))) +
        ",\"viaCount\":" + std::to_string(hubCount.size()) +
        ",\"directAirlines\":[" + [&]{ std::string a; for (size_t k = 0; k < directAirlines.size(); ++k) a += (k ? "," : "") + q(directAirlines[k]); return a; }() + "]" +
        ",\"totalPairs\":" + std::to_string(pairs.size()) + ",\"pairs\":[";
    for (size_t i = 0; i < pairs.size() && i < LIMIT; ++i) {
        const Pair& p = pairs[i];
        const Airport& x = DB.airports[p.x];
        std::string c1, n1, c2, n2;
        airlineOf(DB.routes[p.r1], c1, n1);
        airlineOf(DB.routes[p.r2], c2, n2);
        if (i) out += ",";
        out += "{\"via\":" + q(x.iata) + ",\"viaName\":" + q(x.name) + ",\"viaCity\":" + q(x.city) +
               ",\"viaCountry\":" + q(x.country) +
               ",\"viaLat\":" + fmtDouble(x.latitude) + ",\"viaLon\":" + fmtDouble(x.longitude) +
               ",\"airline1\":" + q(c1) + ",\"airline1Name\":" + q(n1) +
               ",\"airline2\":" + q(c2) + ",\"airline2Name\":" + q(n2) +
               ",\"miles1\":" + std::to_string((long)std::lround(p.m1)) +
               ",\"miles2\":" + std::to_string((long)std::lround(p.m2)) +
               ",\"miles\":" + std::to_string((long)std::lround(p.m1 + p.m2)) + "}";
    }
    out += "],\"hubs\":[";
    for (size_t i = 0; i < hubs.size(); ++i) {
        const Airport& x = DB.airports[hubs[i].first];
        double m = milesBetween(DB.airports[s], x) + milesBetween(x, DB.airports[d]);
        if (i) out += ",";
        out += "{\"iata\":" + q(x.iata) + ",\"name\":" + q(x.name) + ",\"city\":" + q(x.city) +
               ",\"country\":" + q(x.country) + ",\"latitude\":" + fmtDouble(x.latitude) +
               ",\"longitude\":" + fmtDouble(x.longitude) + ",\"routes\":" + std::to_string(hubs[i].second) +
               ",\"miles\":" + std::to_string((long)std::lround(m)) + "}";
    }
    return out + "]}";
}

static std::string apiAllAirports() {
    std::string out = "{\"rows\":[";
    for (size_t i = 0; i < DB.airportsSortedByIata.size(); ++i) {
        if (i) out += ",";
        out += airportJson(DB.airports[DB.airportsSortedByIata[i]]);
    }
    return out + "]}";
}

// 2.3  Get ID
static std::string apiId() {
    return std::string("{\"name\":") + q(STUDENT_NAME) + ",\"studentId\":" + q(STUDENT_ID) + "}";
}

static std::string apiStats() {
    return "{\"airlines\":" + std::to_string(DB.airlines.size()) +
           ",\"airports\":" + std::to_string(DB.airports.size()) +
           ",\"routes\":" + std::to_string(DB.routes.size()) + "}";
}

// Extension IV.1: Get Code - return this program's own source
static std::string readFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return "";
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

// Wrap the source in a page with a "Back to site" bar
static std::string codePage(const std::string& src) {
    std::string esc;
    esc.reserve(src.size() + src.size() / 10);
    for (char c : src) {
        if (c == '<') esc += "&lt;";
        else if (c == '>') esc += "&gt;";
        else if (c == '&') esc += "&amp;";
        else esc += c;
    }
    int lines = (int)std::count(src.begin(), src.end(), '\n');
    return std::string(
        "<!DOCTYPE html><html lang=\"en\"><head><meta charset=\"utf-8\">"
        "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">"
        "<title>Source Code · Routely</title><style>"
        "body{margin:0;font:15px -apple-system,system-ui,sans-serif;background:#fff;color:#141414}"
        ".bar{position:sticky;top:0;display:flex;gap:12px;align-items:center;flex-wrap:wrap;color:#141414;padding:16px 28px;background:rgba(255,255,255,.95);border-bottom:1px solid #ececec}"
        ".bar a{color:#fff;text-decoration:none;background:#141414;border:1px solid #141414;padding:9px 16px;font-size:11.5px;letter-spacing:.16em;text-transform:uppercase}"
        ".bar a.alt{background:#fff;color:#141414;border:1px solid #ececec}"
        ".bar span{color:#8a8a8a;font-size:13px;margin-left:auto}"
        "pre{margin:0;padding:22px 28px;font:13px/1.6 ui-monospace,Menlo,Consolas,monospace;white-space:pre;overflow:auto;background:#fff;color:#2a2a2a;counter-reset:l}"
        "</style></head><body><div class=\"bar\">"
        "<a href=\"/\">&larr; Back to site</a>"
        "<a class=\"alt\" href=\"/code.txt\" download=\"main.cpp\">Download main.cpp</a>"
        "<span>main.cpp &middot; ") + std::to_string(lines) +
        " lines of Vibe-generated C++</span></div><pre>" + esc + "</pre></body></html>";
}

// ---------------------------------------------------------------------
//  Front-end page (HTML + JS embedded as a C++ raw string)
// ---------------------------------------------------------------------
static const char* INDEX_HTML = R"HTML(<!DOCTYPE html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Routely · OpenFlights Air Travel Database</title>
<link rel="stylesheet" href="https://unpkg.com/leaflet@1.9.4/dist/leaflet.css" crossorigin="">
<link rel="icon" href="data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 24 24'%3E%3Cpath fill='%23141414' d='M21 16v-2l-8-5V3.5a1.5 1.5 0 0 0-3 0V9l-8 5v2l8-2.5V19l-2 1.5V22l3.5-1 3.5 1v-1.5L13 19v-5.5z'/%3E%3C/svg%3E">
<style>
 :root{--bg:#ffffff;--card:#ffffff;--ink:#141414;--muted:#8a8a8a;--line:#ececec;--soft:#fafafa;--pink:#e7a1b8;--pink-ink:#c2577d;--good:#3d8b6a;--bad:#b4473f}
 *{box-sizing:border-box}
 body{margin:0;font:14.5px/1.55 -apple-system,BlinkMacSystemFont,"SF Pro Text","Helvetica Neue",system-ui,sans-serif;background:var(--bg);color:var(--ink);-webkit-font-smoothing:antialiased}
 a{color:var(--ink);text-decoration:underline;text-decoration-color:var(--pink);text-underline-offset:3px}
 .serif{font-family:"New York","Iowan Old Style","Playfair Display",Georgia,serif;font-weight:400}
 /* hero */
 .hero{padding:56px 0 36px;border-bottom:1px solid var(--line)}
 .hero .inner{padding:0 40px}
 .inner{max-width:1180px;margin:0 auto}
 .eyebrow{font-size:11px;letter-spacing:.24em;text-transform:uppercase;color:var(--muted);display:flex;align-items:center;gap:10px}
 .eyebrow i{width:6px;height:6px;border-radius:50%;background:var(--pink);display:inline-block}
 .hero h1{margin:14px 0 6px;font-size:54px;line-height:1.02;letter-spacing:-.02em}
 .hero p{margin:0;color:var(--muted);max-width:560px}
 .stats{display:flex;gap:48px;margin-top:36px;flex-wrap:wrap}
 .stat b{display:block;font-size:30px;font-weight:300;letter-spacing:-.02em;font-variant-numeric:tabular-nums}
 .stat span{font-size:11px;letter-spacing:.2em;text-transform:uppercase;color:var(--muted)}
 /* nav */
 nav{position:sticky;top:0;z-index:5;background:rgba(255,255,255,.92);backdrop-filter:blur(10px);-webkit-backdrop-filter:blur(10px);border-bottom:1px solid var(--line)}
 .tabs{max-width:1180px;margin:0 auto;padding:0 40px;display:flex;gap:30px;flex-wrap:wrap}
 .tabs button{border:0;background:none;padding:16px 0;cursor:pointer;font:inherit;font-size:12px;letter-spacing:.16em;text-transform:uppercase;color:var(--muted);border-bottom:1.5px solid transparent;margin-bottom:-1px;transition:color .15s}
 .tabs button:hover{color:var(--ink)}
 .tabs button.on{color:var(--ink);border-bottom-color:var(--pink-ink)}
 .tabs .spacer{flex:1}
 .tabs svg{display:none}
 /* layout */
 main{max-width:1180px;margin:0 auto;padding:44px 40px 60px}
 .grid2{display:grid;grid-template-columns:repeat(auto-fit,minmax(420px,1fr));gap:56px}
 .card{padding:0 0 40px;margin-bottom:40px;border-bottom:1px solid var(--line)}
 .card:last-child,.grid2 .card{border-bottom:0}
 .card h2{margin:0 0 4px;font-family:"New York","Iowan Old Style",Georgia,serif;font-weight:400;font-size:26px;letter-spacing:-.01em}
 .card .sub{margin:0 0 22px;color:var(--muted);font-size:13.5px}
 .search{display:flex;gap:12px;align-items:flex-end;flex-wrap:wrap}
 .field svg{display:none}
 .field input{font:400 22px/1 ui-monospace,"SF Mono",Menlo,monospace;letter-spacing:.2em;padding:8px 2px;border:0;border-bottom:1px solid var(--ink);width:150px;text-transform:uppercase;background:transparent;color:var(--ink);outline:none;border-radius:0}
 .field input::placeholder{color:#cfcfcf}
 .field input:focus{border-bottom-color:var(--pink-ink)}
 .go{font:inherit;font-size:11.5px;letter-spacing:.18em;text-transform:uppercase;padding:12px 22px;border:1px solid var(--ink);background:var(--ink);color:#fff;cursor:pointer;border-radius:0;transition:.15s}
 .go:hover{background:#fff;color:var(--ink)}
 .chips{display:flex;gap:14px;flex-wrap:wrap;align-items:center;margin-top:16px;font-size:11px;letter-spacing:.16em;text-transform:uppercase;color:var(--muted)}
 .chip{font:12px ui-monospace,Menlo,monospace;letter-spacing:.08em;border:0;background:none;color:var(--ink);padding:0;cursor:pointer;border-bottom:1px solid var(--line)}
 .chip:hover{border-bottom-color:var(--pink-ink)}
 .alt{font:inherit;font-size:11px;letter-spacing:.16em;text-transform:uppercase;padding:9px 14px;border:1px solid var(--line);background:#fff;color:var(--ink);cursor:pointer;border-radius:0}
 .alt:hover{border-color:var(--ink)}
 .muted{color:var(--muted);font-size:13px}
 .err{margin-top:20px;padding:12px 0;color:var(--bad);border-top:1px solid var(--line);font-size:13.5px}
 .spin{display:inline-block;width:14px;height:14px;border:1px solid var(--line);border-top-color:var(--ink);border-radius:50%;animation:sp .8s linear infinite;vertical-align:-2px;margin-right:10px}
 @keyframes sp{to{transform:rotate(360deg)}}
 .fade{animation:fade .35s ease}
 @keyframes fade{from{opacity:0}to{opacity:1}}
 /* result card */
 .pass{margin-top:28px;display:grid;grid-template-columns:140px 1fr;gap:28px;padding-top:24px;border-top:1px solid var(--line)}
 .stub{display:flex;flex-direction:column;gap:6px}
 .stub .code{font:300 52px/1 ui-monospace,"SF Mono",Menlo,monospace;letter-spacing:.02em}
 .stub .lbl{font-size:10.5px;text-transform:uppercase;letter-spacing:.22em;color:var(--muted)}
 .stub .lbl:first-child{color:var(--pink-ink)}
 .body h3{margin:0 0 2px;font-family:"New York","Iowan Old Style",Georgia,serif;font-weight:400;font-size:24px}
 .body .where{color:var(--muted);font-size:13.5px;margin-bottom:18px}
 .kv{display:grid;grid-template-columns:repeat(auto-fill,minmax(140px,1fr));gap:16px 24px}
 .kv div span{display:block;font-size:10.5px;text-transform:uppercase;letter-spacing:.18em;color:var(--muted);margin-bottom:2px}
 .kv div b{font-weight:400;font-size:14px;word-break:break-word}
 .badge{font-size:10.5px;letter-spacing:.16em;text-transform:uppercase;margin-left:6px}
 .badge.y{color:var(--good)} .badge.n{color:var(--muted)}
 /* tables */
 .tbar{display:flex;gap:12px;align-items:center;flex-wrap:wrap;margin-top:24px}
 .tbar .filter{font:inherit;font-size:13.5px;padding:8px 2px;border:0;border-bottom:1px solid var(--line);background:transparent;color:var(--ink);min-width:260px;outline:none}
 .tbar .filter:focus{border-bottom-color:var(--ink)}
 .tbar .count{margin-left:auto;font-size:11px;letter-spacing:.16em;text-transform:uppercase}
 .wrap{overflow:auto;max-height:64vh;margin-top:14px;border-top:1px solid var(--ink)}
 table{border-collapse:collapse;width:100%;font-size:13px}
 th,td{padding:11px 14px 11px 0;border-bottom:1px solid var(--line);text-align:left;white-space:nowrap}
 th{position:sticky;top:0;background:#fff;font-weight:500;font-size:10.5px;text-transform:uppercase;letter-spacing:.18em;color:var(--muted);z-index:1}
 tbody tr:hover td{background:var(--soft)}
 td.code{font:13px ui-monospace,Menlo,monospace;letter-spacing:.06em}
 td.num{text-align:right;font-variant-numeric:tabular-nums}
 .bar{display:flex;align-items:center;gap:10px;min-width:140px}
 .bar i{display:block;height:2px;background:var(--ink)}
 tbody tr:first-child .bar i{background:var(--pink-ink)}
 .bar b{font-weight:400;font-variant-numeric:tabular-nums;min-width:28px}
 .summary{display:flex;gap:18px;align-items:baseline;margin-top:28px}
 .summary .code{font:300 30px ui-monospace,Menlo,monospace}
 .summary .t{font-family:"New York","Iowan Old Style",Georgia,serif;font-size:20px}
 .summary .m{color:var(--muted);font-size:13px}
 /* about */
 .about{display:flex;gap:30px;align-items:center;flex-wrap:wrap}
 .avatar{width:88px;height:88px;border-radius:50%;display:grid;place-items:center;font:400 30px/1 "New York",Georgia,serif;color:var(--ink);border:1px solid var(--ink);position:relative}
 .avatar::after{content:"";position:absolute;right:4px;top:6px;width:9px;height:9px;border-radius:50%;background:var(--pink)}
 .about h2{font-size:34px;margin:2px 0 0}
 .idpill{display:inline-block;margin-top:10px;font:13px ui-monospace,Menlo,monospace;letter-spacing:.1em;padding-bottom:2px;border-bottom:1px solid var(--pink)}
 .tab{display:none}.tab.on{display:block}
 footer{max-width:1100px;margin:0 auto 40px;padding:24px 0 0;color:var(--muted);font-size:11px;letter-spacing:.16em;text-transform:uppercase;border-top:1px solid var(--line);display:flex;justify-content:space-between;flex-wrap:wrap;gap:8px}
 @media (max-width:640px){.hero{padding:36px 0 28px}.hero .inner{padding:0 20px}footer{margin:0 20px 30px}.hero h1{font-size:40px}.tabs,main,footer{padding-left:20px;padding-right:20px}.tabs{gap:18px}.grid2{grid-template-columns:1fr;gap:20px}.pass{grid-template-columns:1fr;gap:12px}.stats{gap:28px}}
 /* one-stop trips */
 .hop-form{display:flex;gap:18px;align-items:flex-end;flex-wrap:wrap}
 .field label{display:block;font-size:10.5px;letter-spacing:.2em;text-transform:uppercase;color:var(--muted);margin-bottom:4px}
 .hop-arrow{font-size:20px;color:var(--muted);padding-bottom:10px}
 .swap{padding:9px 12px;font-size:15px;letter-spacing:0}
 .answer{margin-top:30px;display:grid;grid-template-columns:repeat(auto-fit,minmax(150px,1fr));gap:20px;padding:22px 0;border-top:1px solid var(--line);border-bottom:1px solid var(--line)}
 .answer b{display:block;font-weight:300;font-size:30px;letter-spacing:-.02em;font-variant-numeric:tabular-nums}
 .answer span{font-size:10.5px;letter-spacing:.2em;text-transform:uppercase;color:var(--muted)}
 .answer .pinkn b{color:var(--pink-ink)}
 .h3{margin:34px 0 12px;font-size:10.5px;letter-spacing:.22em;text-transform:uppercase;color:var(--muted)}
 .hubs{display:grid;grid-template-columns:repeat(auto-fit,minmax(170px,1fr));border-top:1px solid var(--line);border-left:1px solid var(--line)}
 .hub{padding:16px 18px;border-right:1px solid var(--line);border-bottom:1px solid var(--line);cursor:default;transition:background .15s}
 .hub:hover{background:var(--soft)}
 .hub .rank{font-size:10.5px;letter-spacing:.2em;color:var(--pink-ink)}
 .hub .code{display:block;font:300 26px/1.2 ui-monospace,"SF Mono",Menlo,monospace;margin-top:4px}
 .hub .city{color:var(--ink);font-size:13.5px}
 .hub .n{color:var(--muted);font-size:12.5px;margin-top:6px}
 #hopmap{height:440px;border:1px solid var(--line);background:var(--soft);margin-top:-1px}
 #hopmap .leaflet-control-attribution{font-size:10px;background:rgba(255,255,255,.85)}
 .mk{position:relative}
 .mk i{position:absolute;left:-6px;top:-6px;width:12px;height:12px;border-radius:50%;background:#141414;border:2px solid #fff;box-shadow:0 0 0 1px #141414}
 .mk.via i{left:-5px;top:-5px;width:10px;height:10px;background:var(--pink-ink);box-shadow:0 0 0 1px var(--pink-ink)}
 .mk span{position:absolute;left:10px;top:-11px;font:600 11px ui-monospace,Menlo,monospace;letter-spacing:.06em;background:#fff;padding:2px 7px;border:1px solid #e3e3e3;white-space:nowrap;color:#141414}
 .note{margin-top:14px;color:var(--muted);font-size:13px}
 .seg{display:inline-flex;margin:2px 0 28px;border:1px solid var(--ink)}
 .seg button{border:0;background:#fff;color:var(--ink);font:inherit;font-size:11px;letter-spacing:.16em;text-transform:uppercase;padding:10px 18px;cursor:pointer}
 .seg button+button{border-left:1px solid var(--ink)}
 .seg button.on{background:var(--ink);color:#fff}
 .mode{display:none}.mode.on{display:block}
 .rt-cols{display:grid;grid-template-columns:1fr 1fr;gap:44px}
 .opts{border-top:1px solid var(--ink)}
 .opt{display:grid;grid-template-columns:24px 1fr auto;gap:12px;align-items:baseline;padding:12px 6px;border-bottom:1px solid var(--line);cursor:pointer;font-size:13.5px}
 .opt:hover{background:var(--soft)}
 .opt.on{background:var(--soft);box-shadow:inset 2px 0 0 var(--pink-ink)}
 .opt .k{font:11px ui-monospace,Menlo,monospace;color:var(--muted)}
 .opt .m{font-variant-numeric:tabular-nums;white-space:nowrap}
 .opt .best{color:var(--pink-ink);font-size:10px;letter-spacing:.16em;text-transform:uppercase;margin-left:10px}
 .mc-stops{display:flex;flex-wrap:wrap;gap:14px;align-items:flex-end}
 .mc-row{display:flex;align-items:flex-end;gap:2px}
 .mc-row .field input{width:110px}
 .x{border:0;background:none;color:var(--muted);font-size:18px;cursor:pointer;padding:0 4px 8px}
 .x:hover{color:var(--ink)}
 .mc-actions{display:flex;gap:12px;margin-top:22px;align-items:center}
 .legs{border-top:1px solid var(--ink);margin-top:28px}
 .leg{display:grid;grid-template-columns:64px 230px 1fr 90px;gap:20px;align-items:center;padding:16px 0;border-bottom:1px solid var(--line)}
 .leg .n{font-size:10.5px;letter-spacing:.2em;text-transform:uppercase;color:var(--pink-ink)}
 .leg .codes{font:300 21px ui-monospace,"SF Mono",Menlo,monospace}
 .leg .cities{color:var(--muted);font-size:12.5px}
 .leg select{font:inherit;font-size:13.5px;color:var(--ink);border:0;border-bottom:1px solid var(--line);background:transparent;padding:6px 2px;width:100%;cursor:pointer}
 .leg select:focus{outline:none;border-bottom-color:var(--pink-ink)}
 .leg .mi{font-variant-numeric:tabular-nums;font-size:17px;font-weight:300;text-align:right}
 .leg.none .pick{color:var(--bad);font-size:13.5px}
 .rmap{height:420px;border:1px solid var(--line);background:#fff;margin-top:30px}
 @media (max-width:760px){.rt-cols{grid-template-columns:1fr;gap:24px}.leg{grid-template-columns:1fr;gap:6px}.leg .mi{text-align:left}}
 .h3.row{display:flex;justify-content:space-between;align-items:center}
 .linkbtn{border:0;background:none;font:inherit;font-size:10.5px;letter-spacing:.2em;text-transform:uppercase;color:var(--ink);cursor:pointer;border-bottom:1px solid var(--pink-ink);padding:0 0 2px}
 .hub{cursor:pointer}
 .hub.hl{background:var(--soft)}
 .hub.on{background:var(--soft);box-shadow:inset 0 -2px 0 var(--pink-ink)}
 #hopmap{background:#fff}
 .leaflet-container{font-family:inherit}
 .leaflet-tooltip.ctip{background:#141414;color:#fff;border:0;border-radius:0;box-shadow:none;font-size:12px;line-height:1.45;padding:6px 10px}
 .leaflet-tooltip.ctip b{font-weight:600}
 .leaflet-tooltip.ctip:before{display:none}
 .leaflet-bar a{border-radius:0!important;color:#141414}
 .leaflet-bar{border-radius:0!important;border:1px solid #e3e3e3!important;box-shadow:none!important}
</style></head><body>

<header class="hero"><div class="inner">
 <div class="eyebrow"><i></i>OpenFlights Air Travel Database</div>
 <h1 class="serif">Routely</h1>
 <p>Search airlines, airports and routes around the world. Built in C++ by Selene Cortes.</p>
 <div class="stats">
  <div class="stat"><b id="s-al">—</b><span>Airlines</span></div>
  <div class="stat"><b id="s-ap">—</b><span>Airports</span></div>
  <div class="stat"><b id="s-rt">—</b><span>Routes</span></div>
 </div>
</div></header>

<nav><div class="tabs">
 <button data-t="lookup" class="on"><svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><circle cx="11" cy="11" r="7"/><path d="m20 20-3.5-3.5"/></svg>Lookup</button>
 <button data-t="reports"><svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><path d="M4 20V10M10 20V4M16 20v-7M22 20H2"/></svg>Route Reports</button>
 <button data-t="onehop"><svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><circle cx="5" cy="18" r="2"/><circle cx="19" cy="6" r="2"/><path d="M7 17c6-1 4-9 10-10"/></svg>Plan a Trip</button>
 <button data-t="airlines"><svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><path d="M21 16v-2l-8-5V3.5a1.5 1.5 0 0 0-3 0V9l-8 5v2l8-2.5V19l-2 1.5V22l3.5-1 3.5 1v-1.5L13 19v-5.5z"/></svg>All Airlines</button>
 <button data-t="airports"><svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><path d="M12 21s-7-6.2-7-11.5a7 7 0 0 1 14 0C19 14.8 12 21 12 21z"/><circle cx="12" cy="9.5" r="2.5"/></svg>All Airports</button>
 <button data-t="about"><svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><circle cx="12" cy="8" r="4"/><path d="M4 21a8 8 0 0 1 16 0"/></svg>Get ID</button>
 <span class="spacer"></span>
 <button onclick="location.href='/code'"><svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><path d="m8 6-6 6 6 6M16 6l6 6-6 6"/></svg>Get Code</button>
</div></nav>

<main>
 <section class="tab on" id="lookup"><div class="grid2">
  <div class="card"><h2>Find an airline</h2><p class="sub">Enter a 2-character IATA airline code.</p>
   <div class="search"><div class="field"><svg viewBox="0 0 24 24" fill="currentColor"><path d="M21 16v-2l-8-5V3.5a1.5 1.5 0 0 0-3 0V9l-8 5v2l8-2.5V19l-2 1.5V22l3.5-1 3.5 1v-1.5L13 19v-5.5z"/></svg><input id="alc" placeholder="AA" maxlength="3"></div><button class="go" onclick="lookupAirline()">Search</button></div>
   <div class="chips">Try <button class="chip" data-for="alc">AA</button><button class="chip" data-for="alc">UA</button><button class="chip" data-for="alc">DL</button><button class="chip" data-for="alc">WN</button><button class="chip" data-for="alc">BA</button></div>
   <div id="alout"></div></div>
  <div class="card"><h2>Find an airport</h2><p class="sub">Enter a 3-character IATA airport code.</p>
   <div class="search"><div class="field"><svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><path d="M12 21s-7-6.2-7-11.5a7 7 0 0 1 14 0C19 14.8 12 21 12 21z"/><circle cx="12" cy="9.5" r="2.5"/></svg><input id="apc" placeholder="SFO" maxlength="4"></div><button class="go" onclick="lookupAirport()">Search</button></div>
   <div class="chips">Try <button class="chip" data-for="apc">SFO</button><button class="chip" data-for="apc">SJC</button><button class="chip" data-for="apc">LAX</button><button class="chip" data-for="apc">JFK</button><button class="chip" data-for="apc">LHR</button></div>
   <div id="apout"></div></div>
 </div></section>

 <section class="tab" id="reports">
  <div class="card"><h2>Airports served by an airline</h2><p class="sub">Every airport on the airline's routes, ranked by number of routes to or from it.</p>
   <div class="search"><div class="field"><svg viewBox="0 0 24 24" fill="currentColor"><path d="M21 16v-2l-8-5V3.5a1.5 1.5 0 0 0-3 0V9l-8 5v2l8-2.5V19l-2 1.5V22l3.5-1 3.5 1v-1.5L13 19v-5.5z"/></svg><input id="r1" placeholder="UA" maxlength="3"></div><button class="go" onclick="repAirline()">Run report</button></div>
   <div class="chips">Try <button class="chip" data-for="r1">UA</button><button class="chip" data-for="r1">AA</button><button class="chip" data-for="r1">AS</button><button class="chip" data-for="r1">B6</button></div>
   <div id="r1out"></div></div>
  <div class="card"><h2>Airlines serving an airport</h2><p class="sub">Every airline flying to or from the airport, ranked by number of routes.</p>
   <div class="search"><div class="field"><svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><path d="M12 21s-7-6.2-7-11.5a7 7 0 0 1 14 0C19 14.8 12 21 12 21z"/><circle cx="12" cy="9.5" r="2.5"/></svg><input id="r2" placeholder="SJC" maxlength="4"></div><button class="go" onclick="repAirport()">Run report</button></div>
   <div class="chips">Try <button class="chip" data-for="r2">SJC</button><button class="chip" data-for="r2">SFO</button><button class="chip" data-for="r2">ORD</button><button class="chip" data-for="r2">ATL</button></div>
   <div id="r2out"></div></div>
 </section>

 <section class="tab" id="onehop">
  <div class="card"><h2>Plan a trip</h2><p class="sub" id="tripsub">Every way to get there with exactly one connection, shortest trip first.</p>
   <div class="seg" role="tablist">
    <button data-mode="one" class="on" onclick="setMode('one')">One way</button><button data-mode="round" onclick="setMode('round')">Round trip</button><button data-mode="multi" onclick="setMode('multi')">Multi-city</button>
   </div>

   <div class="mode on" id="mode-one">
    <div class="hop-form">
     <div class="field"><label for="hf">From</label><input id="hf" placeholder="SJC" maxlength="4"></div>
     <span class="hop-arrow">→</span>
     <div class="field"><label for="ht">To</label><input id="ht" placeholder="LHR" maxlength="4"></div>
     <button class="alt swap" onclick="swapHop()" title="Swap airports">⇄</button>
     <button class="go" onclick="oneHop()">Find trips</button>
    </div>
    <div class="chips">Try <button class="chip hopchip" data-from="SJC" data-to="LHR">SJC → LHR</button><button class="chip hopchip" data-from="SFO" data-to="CDG">SFO → CDG</button><button class="chip hopchip" data-from="LAX" data-to="NRT">LAX → NRT</button><button class="chip hopchip" data-from="SEA" data-to="FCO">SEA → FCO</button><button class="chip hopchip" data-from="JFK" data-to="SYD">JFK → SYD</button></div>
    <div id="hopout"></div>
   </div>

   <div class="mode" id="mode-round">
    <div class="hop-form">
     <div class="field"><label for="rf">From</label><input id="rf" placeholder="SJC" maxlength="4"></div>
     <span class="hop-arrow">⇄</span>
     <div class="field"><label for="rt">To</label><input id="rt" placeholder="CDG" maxlength="4"></div>
     <button class="go" onclick="roundTrip()">Find round trips</button>
    </div>
    <div class="chips">Try <button class="chip rtchip" data-from="SJC" data-to="CDG">SJC ⇄ CDG</button><button class="chip rtchip" data-from="SFO" data-to="HNL">SFO ⇄ HNL</button><button class="chip rtchip" data-from="LAX" data-to="MEX">LAX ⇄ MEX</button><button class="chip rtchip" data-from="SJC" data-to="NRT">SJC ⇄ NRT</button></div>
    <div id="rtout"></div>
   </div>

   <div class="mode" id="mode-multi">
    <div class="mc-stops" id="mcstops"></div>
    <div class="mc-actions"><button class="alt" id="mcadd" onclick="mcAdd()">+ Add city</button><button class="go" onclick="multiCity()">Plan trip</button></div>
    <div class="chips">Try <button class="chip mcchip" data-route="SJC LHR CDG SJC">SJC → LHR → CDG → SJC</button><button class="chip mcchip" data-route="SFO NRT ICN SFO">SFO → NRT → ICN → SFO</button><button class="chip mcchip" data-route="LAX MEX CUN LAX">LAX → MEX → CUN → LAX</button></div>
    <div id="mcout"></div>
   </div>
  </div>
 </section>

 <section class="tab" id="airlines"><div class="card"><h2>All airlines</h2><p class="sub">Ordered by IATA code. Type in the filter box to search any column.</p><div id="allal"><span class="spin"></span><span class="muted">Loading…</span></div></div></section>
 <section class="tab" id="airports"><div class="card"><h2>All airports</h2><p class="sub">Ordered by IATA code. Type in the filter box to search any column.</p><div id="allap"><span class="spin"></span><span class="muted">Loading…</span></div></div></section>

 <section class="tab" id="about"><div class="card"><div class="about" id="idout"><span class="spin"></span></div></div>
  <div class="card"><h2>About this project</h2><p class="sub" style="margin:0">A CIS 22C (Data Structures &amp; Algorithms) extra-credit project at De Anza College. The whole site, from the HTTP server to this page, is one Vibe-coded C++17 program that loads the OpenFlights airlines, airports and routes files into memory and answers every query from hash-map indexes and adjacency lists. Data: <a href="https://openflights.org/data.php" target="_blank" rel="noopener">openflights.org</a>.</p></div>
 </section>
</main>
<script src="https://unpkg.com/leaflet@1.9.4/dist/leaflet.js" crossorigin=""></script>
<script src="https://cdn.jsdelivr.net/npm/topojson-client@3/dist/topojson-client.min.js"></script>
<footer><span>Routely — Selene Cortes</span><span>CIS 22C · De Anza College · Data: OpenFlights</span></footer>

<script>
const AL_COLS=[['iata','IATA'],['icao','ICAO'],['name','Name'],['alias','Alias'],['callsign','Callsign'],['country','Country'],['active','Active']];
const AP_COLS=[['iata','IATA'],['icao','ICAO'],['name','Name'],['city','City'],['country','Country'],['latitude','Latitude'],['longitude','Longitude'],['altitude','Altitude (ft)'],['timezone','UTC offset'],['dst','DST'],['tz','Tz database'],['type','Type'],['source','Source']];
const esc=s=>String(s??'').replace(/[&<>"]/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;'}[c]));
const dash=v=>(v===''||v==null)?'<span class=muted>—</span>':esc(v);
const fmt=n=>Number(n).toLocaleString();
async function api(u){const r=await fetch(u);const j=await r.json();if(!r.ok)throw new Error(j.error||r.statusText);return j;}
const loading='<div style="margin-top:14px"><span class="spin"></span><span class="muted">Searching…</span></div>';

function activeBadge(v){return v==='Y'?'<span class="badge y">Active</span>':'<span class="badge n">Inactive</span>';}
function airlinePass(a){
  return `<div class="pass fade"><div class="stub"><span class="lbl">Airline</span><span class="code">${esc(a.iata)}</span><span class="lbl">${esc(a.icao)||'&nbsp;'}</span></div>
   <div class="body"><h3>${esc(a.name)}</h3><div class="where">${esc(a.country)||'Unknown country'} &nbsp;${activeBadge(a.active)}</div>
   <div class="kv"><div><span>IATA</span><b>${dash(a.iata)}</b></div><div><span>ICAO</span><b>${dash(a.icao)}</b></div>
   <div><span>Callsign</span><b>${dash(a.callsign)}</b></div><div><span>Alias</span><b>${dash(a.alias)}</b></div>
   <div><span>Country</span><b>${dash(a.country)}</b></div><div><span>Active</span><b>${dash(a.active)}</b></div></div></div></div>`;
}
function airportPass(a){
  const map=`https://www.openstreetmap.org/?mlat=${a.latitude}&mlon=${a.longitude}#map=12/${a.latitude}/${a.longitude}`;
  return `<div class="pass fade"><div class="stub"><span class="lbl">Airport</span><span class="code">${esc(a.iata)}</span><span class="lbl">${esc(a.icao)||'&nbsp;'}</span></div>
   <div class="body"><h3>${esc(a.name)}</h3><div class="where">${esc(a.city)}, ${esc(a.country)} · <a href="${map}" target="_blank" rel="noopener">View on map ↗</a></div>
   <div class="kv"><div><span>IATA</span><b>${dash(a.iata)}</b></div><div><span>ICAO</span><b>${dash(a.icao)}</b></div>
   <div><span>City</span><b>${dash(a.city)}</b></div><div><span>Country</span><b>${dash(a.country)}</b></div>
   <div><span>Latitude</span><b>${dash(a.latitude)}</b></div><div><span>Longitude</span><b>${dash(a.longitude)}</b></div>
   <div><span>Altitude</span><b>${a.altitude?esc(a.altitude)+' ft':dash('')}</b></div><div><span>UTC offset</span><b>${dash(a.timezone)}</b></div>
   <div><span>DST</span><b>${dash(a.dst)}</b></div><div><span>Tz database</span><b>${dash(a.tz)}</b></div>
   <div><span>Type</span><b>${dash(a.type)}</b></div><div><span>Source</span><b>${dash(a.source)}</b></div></div></div></div>`;
}

let TID=0;const TABLES={};
function table(rows,cols,name){
  if(!rows.length)return '<p class="muted" style="margin-top:14px">No rows.</p>';
  const id='t'+(++TID);TABLES[id]={rows,cols,name};
  const max=Math.max(1,...rows.map(r=>r.routes||0));
  const cell=(r,k)=>{
    if(k==='routes')return `<td><div class="bar"><b>${r.routes}</b><i style="width:${Math.max(4,100*r.routes/max)}px"></i></div></td>`;
    if(k==='iata')return `<td class="code">${esc(r[k])}</td>`;
    if(typeof r[k]==='number')return `<td class="num">${Number.isInteger(r[k])?fmt(r[k]):esc(r[k])}</td>`;
    return `<td>${esc(r[k])}</td>`;};
  return `<div class="tbar fade"><input class="filter" placeholder="Filter rows…" oninput="filt('${id}',this.value)">
    <button class="alt" onclick="csv('${id}')">Download CSV</button><span class="muted count" id="${id}c">${fmt(rows.length)} rows</span></div>
   <div class="wrap fade"><table><thead><tr>${cols.map(c=>`<th>${c[1]}</th>`).join('')}</tr></thead><tbody id="${id}">`+
   rows.map(r=>'<tr>'+cols.map(([k])=>cell(r,k)).join('')+'</tr>').join('')+'</tbody></table></div>';
}
function filt(id,q){q=q.toLowerCase();let n=0;
  for(const tr of document.getElementById(id).rows){const ok=!q||tr.textContent.toLowerCase().includes(q);tr.style.display=ok?'':'none';if(ok)n++;}
  document.getElementById(id+'c').textContent=fmt(n)+' rows';}
function csv(id){const {rows,cols,name}=TABLES[id];
  const cell=v=>{v=String(v??'');return /[",\n]/.test(v)?'"'+v.replace(/"/g,'""')+'"':v;};
  const text=[cols.map(c=>c[1]).join(',')].concat(rows.map(r=>cols.map(([k])=>cell(r[k])).join(','))).join('\n');
  const a=document.createElement('a');a.href=URL.createObjectURL(new Blob([text],{type:'text/csv'}));a.download=name+'.csv';a.click();}

const val=id=>document.getElementById(id).value.trim().toUpperCase();
const out=(id,h)=>document.getElementById(id).innerHTML=h;
const fail=(id,e)=>out(id,`<div class="err fade">${esc(e.message)}</div>`);

async function lookupAirline(){const c=val('alc');if(!c)return;out('alout',loading);
  try{const j=await api('/api/airline?iata='+encodeURIComponent(c));let h=airlinePass(j.airline);
   if(j.others.length)h+=`<p class="muted" style="margin:16px 0 0">${j.others.length} other airline record(s) in the data also use the code <b>${esc(c)}</b>:</p>`+table(j.others,AL_COLS,'airlines_'+c);
   out('alout',h);}catch(e){fail('alout',e);}}
async function lookupAirport(){const c=val('apc');if(!c)return;out('apout',loading);
  try{const j=await api('/api/airport?iata='+encodeURIComponent(c));out('apout',airportPass(j.airport));}catch(e){fail('apout',e);}}
async function repAirline(){const c=val('r1');if(!c)return;out('r1out',loading);
  try{const j=await api('/api/report/airline-airports?iata='+encodeURIComponent(c));
   out('r1out',`<div class="summary fade"><span class="code">${esc(j.airline.iata)}</span><div><div class="t">${esc(j.airline.name)}</div><div class="m">${fmt(j.totalRoutes)} routes · ${fmt(j.rows.length)} airports</div></div></div>`+
    table(j.rows,[['routes','# Routes']].concat(AP_COLS),'airline_'+c+'_airports'));}catch(e){fail('r1out',e);}}
async function repAirport(){const c=val('r2');if(!c)return;out('r2out',loading);
  try{const j=await api('/api/report/airport-airlines?iata='+encodeURIComponent(c));
   out('r2out',`<div class="summary fade"><span class="code">${esc(j.airport.iata)}</span><div><div class="t">${esc(j.airport.name)}</div><div class="m">${esc(j.airport.city)}, ${esc(j.airport.country)} · ${fmt(j.rows.length)} airlines</div></div></div>`+
    table(j.rows,[['routes','# Routes']].concat(AL_COLS),'airport_'+c+'_airlines'));}catch(e){fail('r2out',e);}}

// ---------- one-stop trips ----------
function swapHop(){const a=document.getElementById('hf'),b=document.getElementById('ht');[a.value,b.value]=[b.value,a.value];}
function adjLon(lon,ref){while(lon-ref>180)lon-=360;while(lon-ref<-180)lon+=360;return lon;}
function arc(p,q){const r=Math.PI/180,la1=p[0]*r,lo1=p[1]*r,la2=q[0]*r,lo2=q[1]*r;
  const d=2*Math.asin(Math.sqrt(Math.sin((la2-la1)/2)**2+Math.cos(la1)*Math.cos(la2)*Math.sin((lo2-lo1)/2)**2));
  if(!d)return[p.slice(),q.slice()];const pts=[];
  for(let i=0;i<=48;i++){const f=i/48,A=Math.sin((1-f)*d)/Math.sin(d),B=Math.sin(f*d)/Math.sin(d);
    const x=A*Math.cos(la1)*Math.cos(lo1)+B*Math.cos(la2)*Math.cos(lo2),y=A*Math.cos(la1)*Math.sin(lo1)+B*Math.cos(la2)*Math.sin(lo2),z=A*Math.sin(la1)+B*Math.sin(la2);
    pts.push([Math.atan2(z,Math.hypot(x,y))/r,Math.atan2(y,x)/r]);}
  for(let i=1;i<pts.length;i++)pts[i][1]=adjLon(pts[i][1],pts[i-1][1]);return pts;}
function shift(pts,lon){const off=Math.round((lon-pts[0][1])/360)*360;return pts.map(p=>[p[0],p[1]+off]);}
let HOPMAP=null,HOPLINES={},HOPJ=null,WORLD=null;
function pin(lat,lon,label,cls,tip){const m=L.marker([lat,lon],{icon:L.divIcon({className:'',html:`<div class="mk ${cls||''}"><i></i><span>${esc(label)}</span></div>`,iconSize:[0,0]}),keyboard:false});
  if(tip)m.bindTooltip(tip,{className:'ctip',direction:'top',offset:[0,-10]});return m;}
async function worldLayer(){
  if(WORLD)return WORLD;
  const r=await fetch('https://cdn.jsdelivr.net/npm/world-atlas@2/countries-110m.json');const topo=await r.json();
  WORLD=topojson.feature(topo,topo.objects.countries);return WORLD;}
// One clean base map: a starting view FIRST (Leaflet can't draw shapes before it has one), then our own country shapes.
async function makeMap(el){
  if(el._map){try{el._map.remove();}catch(e){}el._map=null;}
  const m=L.map(el,{scrollWheelZoom:false,minZoom:1,maxZoom:9,zoomSnap:.25,worldCopyJump:false,attributionControl:true});
  m.setView([30,0],2);el._map=m;
  const ac=m.attributionControl;if(ac&&ac.setPrefix)ac.setPrefix(false);
  m.on('click',()=>m.scrollWheelZoom.enable());m.on('mouseout',()=>m.scrollWheelZoom.disable());
  try{const w=await worldLayer();
    [-360,0,360].forEach(off=>{L.geoJSON(w,{coordsToLatLng:c=>L.latLng(c[1],c[0]+off),
      style:{fillColor:'#eeeeee',fillOpacity:1,color:'#ffffff',weight:.8},
      onEachFeature:(f,l)=>{l.bindTooltip(esc(f.properties.name||''),{sticky:true,className:'ctip'});
        l.on({mouseover:e=>e.target.setStyle({fillColor:'#e0e0e0'}),mouseout:e=>e.target.setStyle({fillColor:'#eeeeee'})});}}).addTo(m);});
    if(ac&&ac.addAttribution)ac.addAttribution('Map: <a href="https://www.naturalearthdata.com/">Natural Earth</a>');
  }catch(e){L.tileLayer('https://tile.openstreetmap.org/{z}/{x}/{y}.png',{maxZoom:9,attribution:'&copy; <a href="https://www.openstreetmap.org/copyright">OpenStreetMap</a>'}).addTo(m);}
  return m;}
async function drawHopMap(j){
  HOPJ=j;const el=document.getElementById('hopmap');if(!el)return;
  if(!window.L){el.innerHTML='<p class="muted" style="padding:20px">The map could not load. Check your internet connection.</p>';return;}
  HOPLINES={};const m=await makeMap(el);HOPMAP=m;
  // ---- routes ----
  const S=[j.src.latitude,j.src.longitude],D0=[j.dst.latitude,j.dst.longitude];
  const all=[S];let D=[D0[0],adjLon(D0[1],S[1])];
  if(j.directExists){const p=shift(arc(S,D0),S[1]);
    L.polyline(p,{color:'#141414',weight:1,dashArray:'3 5',opacity:.55}).bindTooltip(`Nonstop · ${fmt(j.directMiles)} mi`,{sticky:true,className:'ctip'}).addTo(m);}
  j.hubs.slice().reverse().forEach((h,ri)=>{const i=j.hubs.length-1-ri,top=i===0;
    const X=[h.latitude,h.longitude];const l1=shift(arc(S,X),S[1]);const l2=shift(arc(X,D0),l1[l1.length-1][1]);
    const base={color:top?'#c2577d':'#9a9a9a',weight:top?2.5:1.4,opacity:top?1:.85};
    const tip=`<b>${esc(j.src.iata)} → ${esc(h.iata)} → ${esc(j.dst.iata)}</b><br>${fmt(h.miles)} mi · ${fmt(h.routes)} flight combinations`;
    const line=L.polyline(l1.concat(l2),base).bindTooltip(tip,{sticky:true,className:'ctip'}).addTo(m);
    line.on({mouseover:()=>hubHover(h.iata,true),mouseout:()=>hubHover(h.iata,false),click:()=>focusHub(h.iata)});
    const xp=l1[l1.length-1];
    const mk=pin(xp[0],xp[1],h.iata+' · '+h.routes,'via',`<b>${esc(h.city)}</b><br>${esc(h.name)}`).addTo(m);
    mk.on({click:()=>focusHub(h.iata),mouseover:()=>hubHover(h.iata,true),mouseout:()=>hubHover(h.iata,false)});
    HOPLINES[h.iata]={line,base};all.push(xp);D=l2[l2.length-1];});
  pin(S[0],S[1],j.src.iata,'',`<b>From: ${esc(j.src.city)}</b><br>${esc(j.src.name)}`).addTo(m);
  pin(D[0],D[1],j.dst.iata,'',`<b>To: ${esc(j.dst.city)}</b><br>${esc(j.dst.name)}`).addTo(m);all.push(D);
  HOPMAP._home=L.latLngBounds(all);m.fitBounds(HOPMAP._home,{padding:[50,50],maxZoom:6});
}
let FOCUS=null;
function hubHover(code,on){const h=HOPLINES[code];if(!h)return;
  document.querySelectorAll('.hub').forEach(c=>c.classList.toggle('hl',on&&c.dataset.code===code));
  if(FOCUS&&FOCUS!==code&&!on)return;
  h.line.setStyle(on||FOCUS===code?{color:'#c2577d',weight:3.5,opacity:1}:h.base);if(on)h.line.bringToFront();}
function focusHub(code){
  const prev=FOCUS;FOCUS=(FOCUS===code)?null:code;
  if(prev&&HOPLINES[prev])HOPLINES[prev].line.setStyle(HOPLINES[prev].base);
  document.querySelectorAll('.hub').forEach(c=>c.classList.toggle('on',c.dataset.code===FOCUS));
  const f=document.querySelector('#hopout .filter');
  if(f){f.value=FOCUS||'';f.dispatchEvent(new Event('input'));}
  const rb=document.getElementById('hopreset');if(rb)rb.style.visibility=FOCUS?'visible':'hidden';
  if(!HOPMAP)return;
  if(FOCUS&&HOPLINES[FOCUS]){const h=HOPLINES[FOCUS];h.line.setStyle({color:'#c2577d',weight:3.5,opacity:1});h.line.bringToFront();
    HOPMAP.flyToBounds(h.line.getBounds(),{padding:[60,60],maxZoom:6,duration:.8});}
  else HOPMAP.flyToBounds(HOPMAP._home,{padding:[50,50],maxZoom:6,duration:.8});
}
const HOP_COLS=[['miles','Total mi'],['path','Trip'],['viaCity','Connect in'],['air1','First flight'],['miles1','Leg 1 mi'],['air2','Second flight'],['miles2','Leg 2 mi']];
async function oneHop(){
  const f=val('hf'),t=val('ht');if(!f||!t){out('hopout','<div class="err fade">Enter both airport codes, for example SJC and LHR.</div>');return;}
  out('hopout',loading);
  try{const j=await api('/api/onehop?from='+encodeURIComponent(f)+'&to='+encodeURIComponent(t));
    const s=j.src,d=j.dst;
    let h=`<div class="summary fade"><span class="code">${esc(s.iata)} → ${esc(d.iata)}</span><div><div class="t">${esc(s.city)} to ${esc(d.city)}</div><div class="m">${esc(s.name)} → ${esc(d.name)}</div></div></div>`;
    h+=`<div class="answer fade">
      <div class="pinkn"><b>${fmt(j.totalPairs)}</b><span>One-stop trips</span></div>
      <div><b>${fmt(j.viaCount)}</b><span>Places to connect</span></div>
      <div><b>${j.pairs.length?fmt(j.pairs[0].miles)+' mi':'—'}</b><span>Shortest trip${j.pairs.length?' · via '+esc(j.pairs[0].via):''}</span></div>
      <div><b>${j.directExists?fmt(j.directMiles)+' mi':'None'}</b><span>Nonstop option</span></div></div>`;
    if(!j.totalPairs){h+=`<p class="note">No one-stop trips between ${esc(s.iata)} and ${esc(d.iata)} in the OpenFlights data.${j.directExists?' There is a nonstop flight, though.':''}</p>`;out('hopout',h);return;}
    FOCUS=null;h+=`<div class="h3 row"><span>Top ${j.hubs.length} connecting cities · click one to see its trips</span><button id="hopreset" class="linkbtn" style="visibility:hidden" onclick="focusHub(FOCUS)">Show all</button></div><div class="hubs fade">`+
      j.hubs.map((x,i)=>`<div class="hub" data-code="${esc(x.iata)}" title="Show trips via ${esc(x.iata)}" onclick="focusHub('${esc(x.iata)}')" onmouseenter="hubHover('${esc(x.iata)}',true)" onmouseleave="hubHover('${esc(x.iata)}',false)">
        <span class="rank">No. ${i+1}</span><span class="code">${esc(x.iata)}</span><div class="city">${esc(x.city)}, ${esc(x.country)}</div>
        <div class="n">${fmt(x.routes)} combinations · ${fmt(x.miles)} mi</div></div>`).join('')+`</div><div id="hopmap"></div><p class="note">Drag to move · scroll or +/− to zoom · hover a country, route or city for details</p>`;
    const rows=j.pairs.map(p=>({miles:p.miles,path:`${s.iata} → ${p.via} → ${d.iata}`,viaCity:`${p.viaCity}, ${p.viaCountry}`,
      air1:p.airline1+(p.airline1Name?' · '+p.airline1Name:''),miles1:p.miles1,air2:p.airline2+(p.airline2Name?' · '+p.airline2Name:''),miles2:p.miles2}));
    h+=`<div class="h3">Every one-stop trip · shortest first</div>`+table(rows,HOP_COLS,`onestop_${s.iata}_${d.iata}`);
    if(j.totalPairs>j.pairs.length)h+=`<p class="note">Showing the ${fmt(j.pairs.length)} shortest of ${fmt(j.totalPairs)} trips.</p>`;
    out('hopout',h);drawHopMap(j);
  }catch(e){fail('hopout',e);}
}
document.querySelectorAll('.hopchip').forEach(c=>c.onclick=()=>{document.getElementById('hf').value=c.dataset.from;document.getElementById('ht').value=c.dataset.to;oneHop();});

// ---------- trip planner: shared helpers ----------
const SUBS={one:'Every way to get there with exactly one connection, shortest trip first.',
  round:'There and back: the best nonstop and one-stop options each way. Click an option to see it on the map.',
  multi:'Visit several cities in order. Routely picks the best flight for each leg; change any leg from its menu.'};
function setMode(m){
  document.querySelectorAll('.seg button').forEach(b=>b.classList.toggle('on',b.dataset.mode===m));
  document.querySelectorAll('.mode').forEach(d=>d.classList.toggle('on',d.id==='mode-'+m));
  document.getElementById('tripsub').textContent=SUBS[m];
  const mp=document.querySelector('#mode-'+m+' .rmap, #mode-'+m+' #hopmap');if(mp&&mp._map)setTimeout(()=>mp._map.invalidateSize(),50);}
async function legOptions(a,b){
  const j=await api('/api/onehop?from='+encodeURIComponent(a)+'&to='+encodeURIComponent(b));
  const opts=[];
  if(j.directExists)opts.push({kind:'nonstop',miles:j.directMiles,airlines:j.directAirlines});
  const by=new Map();
  for(const p of j.pairs){if(!by.has(p.via))by.set(p.via,{kind:'stop',via:p.via,viaCity:p.viaCity,viaCountry:p.viaCountry,lat:p.viaLat,lon:p.viaLon,miles:p.miles,combos:[]});
    by.get(p.via).combos.push(p.airline1+' then '+p.airline2);}
  opts.push(...by.values());opts.sort((x,y)=>x.miles-y.miles||(x.kind==='nonstop'?-1:1));
  return {j,opts};}
function airList(a){return a.length<=3?a.join(', '):a.slice(0,3).join(', ')+' +'+(a.length-3);}
function optText(o){return o.kind==='nonstop'?`Nonstop · ${airList(o.airlines)}`:`1 stop in ${o.via} (${o.viaCity}) · ${o.combos[0]}${o.combos.length>1?' +'+(o.combos.length-1)+' more':''}`;}
function optShort(o){return o.kind==='nonstop'?'nonstop':'via '+o.via;}
function legPoints(j,o){const pts=[[j.src.latitude,j.src.longitude]];if(o&&o.kind==='stop')pts.push([o.lat,o.lon]);pts.push([j.dst.latitude,j.dst.longitude]);return pts;}
// joins great-circle arcs through a list of points, keeping longitudes continuous across the date line
function chainArcs(points,startLon){let out=[],nodes=[];let ref=startLon==null?points[0][1]:startLon;
  for(let i=0;i<points.length-1;i++){let seg=shift(arc(points[i],points[i+1]),i===0?adjLon(points[0][1],ref):out[out.length-1][1]);
    if(i===0)nodes.push(seg[0]);nodes.push(seg[seg.length-1]);out=out.concat(seg);}
  return {line:out,nodes};}

// ---------- round trip ----------
let RT=null;
async function roundTrip(){
  const f=val('rf'),t=val('rt');
  if(!f||!t){out('rtout','<div class="err fade">Enter both airport codes, for example SJC and CDG.</div>');return;}
  out('rtout',loading);
  try{const [go,back]=await Promise.all([legOptions(f,t),legOptions(t,f)]);
    RT={go,back,gi:0,bi:0};renderRT();}catch(e){fail('rtout',e);}}
function optList(opts,sel,side){
  if(!opts.length)return '<p class="note">No nonstop or one-stop flights this way.</p>';
  return '<div class="opts">'+opts.slice(0,8).map((o,i)=>`<div class="opt${i===sel?' on':''}" onclick="pickRT('${side}',${i})">
    <span class="k">${i+1}</span><span>${esc(optText(o))}${i===0?'<span class="best">Best</span>':''}</span><span class="m">${fmt(o.miles)} mi</span></div>`).join('')+'</div>'+
    (opts.length>8?`<p class="note">+ ${opts.length-8} more options</p>`:'');}
function renderRT(){
  const {go,back,gi,bi}=RT,s=go.j.src,d=go.j.dst,g=go.opts[gi],b=back.opts[bi];
  let h=`<div class="summary fade"><span class="code">${esc(s.iata)} ⇄ ${esc(d.iata)}</span><div><div class="t">${esc(s.city)} and back from ${esc(d.city)}</div><div class="m">${esc(s.name)} ⇄ ${esc(d.name)}</div></div></div>`;
  h+=`<div class="answer fade">
    <div class="pinkn"><b>${g&&b?fmt(g.miles+b.miles)+' mi':'—'}</b><span>Round trip${gi||bi?' · your picks':' · best'}</span></div>
    <div><b>${g?fmt(g.miles)+' mi':'—'}</b><span>Going · ${g?esc(optShort(g)):'no route'}</span></div>
    <div><b>${b?fmt(b.miles)+' mi':'—'}</b><span>Returning · ${b?esc(optShort(b)):'no route'}</span></div>
    <div><b>${fmt(go.opts.length+back.opts.length)}</b><span>Options to choose from</span></div></div>`;
  if(!g||!b)h+=`<p class="note">There's no nonstop or one-stop route ${!g?'from '+esc(s.iata)+' to '+esc(d.iata):'back from '+esc(d.iata)+' to '+esc(s.iata)} in the OpenFlights data.</p>`;
  h+=`<div class="rt-cols"><div><div class="h3">Going · ${esc(s.iata)} → ${esc(d.iata)}</div>${optList(go.opts,gi,'go')}</div>
     <div><div class="h3">Returning · ${esc(d.iata)} → ${esc(s.iata)}</div>${optList(back.opts,bi,'back')}</div></div>`;
  h+=`<div class="rmap" id="rtmap"></div><p class="note">Pink = going · black dashed = returning. Drag to move, click the map then scroll to zoom.</p>`;
  out('rtout',h);drawRTMap();}
function pickRT(side,i){if(side==='go')RT.gi=i;else RT.bi=i;renderRT();}
async function drawRTMap(){
  const el=document.getElementById('rtmap');if(!el)return;
  if(!window.L){el.innerHTML='<p class="muted" style="padding:20px">The map could not load.</p>';return;}
  const {go,back,gi,bi}=RT,g=go.opts[gi],b=back.opts[bi],m=await makeMap(el);const all=[];
  if(g){const c=chainArcs(legPoints(go.j,g));L.polyline(c.line,{color:'#c2577d',weight:2.6}).bindTooltip(`<b>Going</b><br>${esc(optText(g))}<br>${fmt(g.miles)} mi`,{sticky:true,className:'ctip'}).addTo(m);
    all.push(...c.nodes);if(g.kind==='stop')pin(c.nodes[1][0],c.nodes[1][1],g.via,'via',`<b>${esc(g.viaCity)}</b><br>Going connection`).addTo(m);}
  if(b){const c=chainArcs(legPoints(back.j,b),go.j.dst.longitude);L.polyline(c.line,{color:'#141414',weight:1.6,dashArray:'4 6'}).bindTooltip(`<b>Returning</b><br>${esc(optText(b))}<br>${fmt(b.miles)} mi`,{sticky:true,className:'ctip'}).addTo(m);
    all.push(...c.nodes);if(b.kind==='stop')pin(c.nodes[1][0],c.nodes[1][1],b.via,'via',`<b>${esc(b.viaCity)}</b><br>Return connection`).addTo(m);}
  const s=go.j.src,d=go.j.dst,dl=adjLon(d.longitude,s.longitude);
  pin(s.latitude,s.longitude,s.iata,'',`<b>${esc(s.city)}</b><br>${esc(s.name)}`).addTo(m);
  pin(d.latitude,dl,d.iata,'',`<b>${esc(d.city)}</b><br>${esc(d.name)}`).addTo(m);
  all.push([s.latitude,s.longitude],[d.latitude,dl]);
  m.fitBounds(L.latLngBounds(all),{padding:[50,50],maxZoom:6});}

// ---------- multi-city ----------
let MC=['','',''],MCR=null;
function mcDraw(){
  document.getElementById('mcstops').innerHTML=MC.map((v,i)=>`${i?'<span class="hop-arrow">→</span>':''}<div class="mc-row"><div class="field"><label for="mc${i}">${i===0?'Start':'City '+(i+1)}</label>
    <input id="mc${i}" class="mcin" data-i="${i}" placeholder="${['SJC','LHR','CDG','SJC','FCO','MAD'][i]}" maxlength="4" value="${esc(v)}"></div>${MC.length>2?`<button class="x" title="Remove" onclick="mcRemove(${i})">×</button>`:''}</div>`).join('');
  document.querySelectorAll('.mcin').forEach(inp=>{inp.oninput=()=>{MC[+inp.dataset.i]=inp.value;};inp.onkeydown=e=>{if(e.key==='Enter')multiCity();};});
  document.getElementById('mcadd').style.display=MC.length>=6?'none':'';}
function mcAdd(){if(MC.length<6){MC.push('');mcDraw();document.getElementById('mc'+(MC.length-1)).focus();}}
function mcRemove(i){MC.splice(i,1);mcDraw();}
async function multiCity(){
  const codes=MC.map(c=>c.trim().toUpperCase());
  if(codes.some(c=>!c)){out('mcout','<div class="err fade">Fill in every city, or remove the empty ones with ×.</div>');return;}
  for(let i=1;i<codes.length;i++)if(codes[i]===codes[i-1]){out('mcout',`<div class="err fade">City ${i} and city ${i+1} are both ${esc(codes[i])}. Pick a different next city.</div>`);return;}
  out('mcout',loading);
  try{const legs=[];for(let i=0;i<codes.length-1;i++)legs.push([codes[i],codes[i+1]]);
    const res=await Promise.all(legs.map(([a,b])=>legOptions(a,b)));
    MCR={legs:res.map(r=>({...r,sel:0}))};renderMC();}catch(e){fail('mcout',e);}}
function renderMC(){
  const L2=MCR.legs,chosen=L2.map(l=>l.opts[l.sel]||null),ok=chosen.filter(Boolean);
  const total=ok.reduce((a,o)=>a+o.miles,0),missing=chosen.length-ok.length;
  const first=L2[0].j.src,last=L2[L2.length-1].j.dst;
  let h=`<div class="summary fade"><span class="code">${L2.map(l=>esc(l.j.src.iata)).join(' → ')} → ${esc(last.iata)}</span><div><div class="t">${L2.length} flights · ${L2.length+1} cities</div><div class="m">${esc(first.city)} to ${esc(last.city)}</div></div></div>`;
  h+=`<div class="answer fade">
    <div class="pinkn"><b>${fmt(total)} mi</b><span>Total distance${missing?' · incomplete':''}</span></div>
    <div><b>${L2.length}</b><span>Legs</span></div>
    <div><b>${ok.filter(o=>o.kind==='nonstop').length}</b><span>Nonstop legs</span></div>
    <div><b>${ok.filter(o=>o.kind==='stop').length}</b><span>Connections</span></div></div>`;
  h+='<div class="legs">'+L2.map((l,i)=>{const o=chosen[i],s=l.j.src,d=l.j.dst;
    return `<div class="leg${o?'':' none'}"><span class="n">Leg ${i+1}</span>
      <div><div class="codes">${esc(s.iata)} → ${esc(d.iata)}</div><div class="cities">${esc(s.city)} to ${esc(d.city)}</div></div>
      <div class="pick">${o?`<select onchange="pickMC(${i},this.value)" aria-label="Flight for leg ${i+1}">${l.opts.slice(0,40).map((x,k)=>`<option value="${k}"${k===l.sel?' selected':''}>${esc(optText(x))} · ${fmt(x.miles)} mi</option>`).join('')}</select>`:'No nonstop or one-stop flights for this leg'}</div>
      <span class="mi">${o?fmt(o.miles)+' mi':'—'}</span></div>`;}).join('')+'</div>';
  if(missing)h+=`<p class="note">${missing} leg${missing>1?'s have':' has'} no nonstop or one-stop route in the OpenFlights data, so the total leaves ${missing>1?'them':'it'} out.</p>`;
  h+=`<div class="rmap" id="mcmap"></div><p class="note">Numbers show the order of your stops. Drag to move, click the map then scroll to zoom.</p>`;
  out('mcout',h);drawMCMap();}
function pickMC(i,k){MCR.legs[i].sel=+k;renderMC();}
async function drawMCMap(){
  const el=document.getElementById('mcmap');if(!el)return;
  if(!window.L){el.innerHTML='<p class="muted" style="padding:20px">The map could not load.</p>';return;}
  const m=await makeMap(el),all=[];let lon=null;
  MCR.legs.forEach((l,i)=>{const o=l.opts[l.sel],s=l.j.src,d=l.j.dst;
    const pts=o?legPoints(l.j,o):[[s.latitude,s.longitude],[d.latitude,d.longitude]];
    const c=chainArcs(pts,lon);lon=c.nodes[c.nodes.length-1][1];
    L.polyline(c.line,o?{color:i%2?'#141414':'#c2577d',weight:2.2}:{color:'#b4473f',weight:1.2,dashArray:'2 6'})
      .bindTooltip(`<b>Leg ${i+1}: ${esc(s.iata)} → ${esc(d.iata)}</b><br>${o?esc(optText(o))+'<br>'+fmt(o.miles)+' mi':'No route found'}`,{sticky:true,className:'ctip'}).addTo(m);
    if(o&&o.kind==='stop')pin(c.nodes[1][0],c.nodes[1][1],o.via,'via',`<b>${esc(o.viaCity)}</b><br>Connection on leg ${i+1}`).addTo(m);
    if(i===0){all.push(c.nodes[0]);pin(c.nodes[0][0],c.nodes[0][1],'1 · '+s.iata,'',`<b>Start: ${esc(s.city)}</b>`).addTo(m);}
    const e=c.nodes[c.nodes.length-1];all.push(...c.nodes);
    pin(e[0],e[1],(i+2)+' · '+d.iata,'',`<b>Stop ${i+2}: ${esc(d.city)}</b>`).addTo(m);});
  m.fitBounds(L.latLngBounds(all),{padding:[50,50],maxZoom:6});}
document.querySelectorAll('.rtchip').forEach(c=>c.onclick=()=>{document.getElementById('rf').value=c.dataset.from;document.getElementById('rt').value=c.dataset.to;roundTrip();});
document.querySelectorAll('.mcchip').forEach(c=>c.onclick=()=>{MC=c.dataset.route.split(' ');mcDraw();multiCity();});
mcDraw();

const loaded={};
async function show(t){
  document.querySelectorAll('.tabs button[data-t]').forEach(b=>b.classList.toggle('on',b.dataset.t===t));
  document.querySelectorAll('.tab').forEach(s=>s.classList.toggle('on',s.id===t));
  history.replaceState(null,'','#'+t);
  if(loaded[t])return;loaded[t]=1;
  try{
    if(t==='airlines'){const j=await api('/api/airlines');out('allal',table(j.rows,AL_COLS,'all_airlines'));}
    if(t==='airports'){const j=await api('/api/airports');out('allap',table(j.rows,AP_COLS,'all_airports'));}
    if(t==='about'){const j=await api('/api/id');const ini=j.name.split(' ').map(w=>w[0]).join('').slice(0,2);
      out('idout',`<div class="avatar">${esc(ini)}</div><div><span class="muted">Created by</span><h2>${esc(j.name)}</h2>
        <div class="idpill">De Anza Student ID · ${esc(j.studentId)}</div><div class="muted" style="margin-top:8px">CIS 22C · Data Structures &amp; Algorithms</div></div>`);}
  }catch(e){loaded[t]=0;fail(t==='airlines'?'allal':t==='airports'?'allap':'idout',e);}
}
const ACT={alc:lookupAirline,apc:lookupAirport,r1:repAirline,r2:repAirport,hf:oneHop,ht:oneHop,rf:roundTrip,rt:roundTrip};
document.querySelectorAll('.tabs button[data-t]').forEach(b=>b.onclick=()=>show(b.dataset.t));
Object.entries(ACT).forEach(([i,f])=>document.getElementById(i).addEventListener('keydown',e=>{if(e.key==='Enter')f();}));
document.querySelectorAll('.chip[data-for]').forEach(c=>c.onclick=()=>{const i=c.dataset.for;document.getElementById(i).value=c.textContent;ACT[i]();});
function countUp(id,n){const el=document.getElementById(id),t0=performance.now();
  (function step(t){const p=Math.min(1,(t-t0)/900),e=1-Math.pow(1-p,3);el.textContent=fmt(Math.round(n*e));if(p<1)requestAnimationFrame(step);})(t0);}
api('/api/stats').then(s=>{countUp('s-al',s.airlines);countUp('s-ap',s.airports);countUp('s-rt',s.routes);}).catch(()=>{});
const start=location.hash.slice(1);if(document.getElementById(start)&&start!=='lookup')show(start);
</script></body></html>)HTML";

// ---------------------------------------------------------------------
//  Tiny HTTP server (GET only, one thread per connection)
// ---------------------------------------------------------------------
static std::string urlDecode(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '+') o += ' ';
        else if (s[i] == '%' && i + 2 < s.size() && std::isxdigit((unsigned char)s[i+1]) && std::isxdigit((unsigned char)s[i+2])) {
            o += (char)std::strtol(s.substr(i + 1, 2).c_str(), nullptr, 16);
            i += 2;
        } else o += s[i];
    }
    return o;
}

static std::map<std::string, std::string> parseQuery(const std::string& qs) {
    std::map<std::string, std::string> m;
    std::stringstream ss(qs);
    std::string kv;
    while (std::getline(ss, kv, '&')) {
        size_t eq = kv.find('=');
        if (eq == std::string::npos) m[urlDecode(kv)] = "";
        else m[urlDecode(kv.substr(0, eq))] = urlDecode(kv.substr(eq + 1));
    }
    return m;
}

static void sendAll(int fd, const std::string& data) {
    size_t sent = 0;
    while (sent < data.size()) {
        ssize_t n = send(fd, data.data() + sent, data.size() - sent, 0);
        if (n <= 0) return;
        sent += (size_t)n;
    }
}

static void respond(int fd, int status, const std::string& type, const std::string& body) {
    const char* text = status == 200 ? "OK" : status == 404 ? "Not Found" :
                       status == 400 ? "Bad Request" : status == 405 ? "Method Not Allowed" : "Error";
    std::ostringstream h;
    h << "HTTP/1.1 " << status << " " << text << "\r\n"
      << "Content-Type: " << type << "\r\n"
      << "Content-Length: " << body.size() << "\r\n"
      << "Access-Control-Allow-Origin: *\r\n"
      << "Cache-Control: no-store\r\n"
      << "Connection: close\r\n\r\n";
    sendAll(fd, h.str() + body);
}

static void handleClient(int fd) {
    std::string req;
    char buf[4096];
    while (req.find("\r\n\r\n") == std::string::npos && req.size() < 65536) {
        ssize_t n = recv(fd, buf, sizeof buf, 0);
        if (n <= 0) break;
        req.append(buf, (size_t)n);
    }
    std::istringstream rl(req.substr(0, req.find("\r\n")));
    std::string method, target;
    rl >> method >> target;
    if (method.empty()) { close(fd); return; }

    std::string path = target, qs;
    size_t qm = target.find('?');
    if (qm != std::string::npos) { path = target.substr(0, qm); qs = target.substr(qm + 1); }
    auto params = parseQuery(qs);
    std::string iata = params.count("iata") ? params["iata"] : "";

    const std::string JSON = "application/json; charset=utf-8";
    int status = 200;

    if (method != "GET" && method != "HEAD") {
        respond(fd, 405, JSON, err("Only GET is supported"));
    } else if (path == "/" || path == "/index.html") {
        respond(fd, 200, "text/html; charset=utf-8", INDEX_HTML);
    } else if (path == "/api/airline") {
        std::string b = iata.empty() ? (status = 400, err("Missing ?iata=")) : apiAirline(iata, status);
        respond(fd, status, JSON, b);
    } else if (path == "/api/airport") {
        std::string b = iata.empty() ? (status = 400, err("Missing ?iata=")) : apiAirport(iata, status);
        respond(fd, status, JSON, b);
    } else if (path == "/api/report/airline-airports") {
        std::string b = iata.empty() ? (status = 400, err("Missing ?iata=")) : apiAirlineAirports(iata, status);
        respond(fd, status, JSON, b);
    } else if (path == "/api/report/airport-airlines") {
        std::string b = iata.empty() ? (status = 400, err("Missing ?iata=")) : apiAirportAirlines(iata, status);
        respond(fd, status, JSON, b);
    } else if (path == "/api/airlines") {
        respond(fd, 200, JSON, apiAllAirlines());
    } else if (path == "/api/onehop") {
        std::string f = params.count("from") ? params["from"] : "", t = params.count("to") ? params["to"] : "";
        size_t lim = 1500;
        if (params.count("limit")) { int v = toInt(params["limit"], 1500); if (v > 0 && v < 1500) lim = (size_t)v; }
        std::string b = (f.empty() || t.empty()) ? (status = 400, err("Missing ?from= and ?to=")) : apiOneHop(f, t, status, lim);
        respond(fd, status, JSON, b);
    } else if (path == "/api/airports") {
        respond(fd, 200, JSON, apiAllAirports());
    } else if (path == "/api/id") {
        respond(fd, 200, JSON, apiId());
    } else if (path == "/api/stats") {
        respond(fd, 200, JSON, apiStats());
    } else if (path == "/code") {
        std::string src = readFile("main.cpp");
        if (src.empty()) respond(fd, 404, "text/plain; charset=utf-8", "main.cpp not found next to the program.");
        else respond(fd, 200, "text/html; charset=utf-8", codePage(src));
    } else if (path == "/code.txt") {
        std::string src = readFile("main.cpp");
        respond(fd, src.empty() ? 404 : 200, "text/plain; charset=utf-8", src.empty() ? "main.cpp not found." : src);
    } else {
        respond(fd, 404, JSON, err("Unknown path " + path));
    }
    close(fd);
}

int main(int argc, char** argv) {
    std::signal(SIGPIPE, SIG_IGN);
    if (argc > 1) DATA_DIR = argv[1];
    int port = 8080;
    if (const char* p = std::getenv("PORT")) port = std::atoi(p);

    std::cout << "Loading OpenFlights data from '" << DATA_DIR << "/' ...\n";
    if (!loadAirlines() || !loadAirports() || !loadRoutes()) {
        std::cerr << "Put airlines.dat, airports.dat and routes.dat in the '" << DATA_DIR << "' folder.\n";
        return 1;
    }
    buildIndexes();
    std::cout << "  " << DB.airlines.size() << " airlines, " << DB.airports.size()
              << " airports, " << DB.routes.size() << " routes\n";

    int server = socket(AF_INET, SOCK_STREAM, 0);
    if (server < 0) { perror("socket"); return 1; }
    int yes = 1;
    setsockopt(server, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons((uint16_t)port);
    if (bind(server, (sockaddr*)&addr, sizeof addr) < 0) { perror("bind (is the port already in use?)"); return 1; }
    if (listen(server, 64) < 0) { perror("listen"); return 1; }
    std::cout << "Serving on http://localhost:" << port << "  (Ctrl+C to stop)\n";

    while (true) {
        sockaddr_in client{};
        socklen_t len = sizeof client;
        int fd = accept(server, (sockaddr*)&client, &len);
        if (fd < 0) continue;
        std::thread(handleClient, fd).detach();   // data is read-only after load -> safe to share
    }
}

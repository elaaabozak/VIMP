#pragma once
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <string_view>

namespace validation {
using Text = std::string_view;

template<class T>
bool number(Text s, T& out) {
    if (s.empty()) return false;
    const auto end = s.data() + s.size();
    auto result = std::from_chars(s.data(), end, out);
    return result.ec == std::errc{} && result.ptr == end;
}

inline bool real(Text s, float& out, float limit = 100000.f) {
    return number(s, out) && std::isfinite(out) && std::abs(out) < limit;
}

// Vehicle fields are rounded on the wire, so the exact boundary is valid.
inline bool vehicleComponent(Text s, float limit) {
    float v;
    return real(s, v) && std::abs(v) <= limit;
}

inline bool model(Text s) {
    if (s.empty() || s.size() > 16) return false;
    uint64_t value = 0;
    auto end = s.data() + s.size();
    auto result = std::from_chars(s.data(), end, value, 16);
    return result.ec == std::errc{} && result.ptr == end && value != 0;
}

template<size_t N>
size_t split(Text s, std::array<Text, N>& fields, char sep = '\t') {
    for (size_t i = 0; i < N; ++i) {
        const auto pos = s.find(sep);
        fields[i] = s.substr(0, pos);
        if (fields[i].empty()) return 0;
        if (pos == Text::npos) return i + 1;
        s.remove_prefix(pos + 1);
    }
    return 0;
}

struct Point {
    float x{}, y{}, z{};
    bool nearTo(Point other, float range) const {
        const float a = x-other.x, b = y-other.y, c = z-other.z;
        return a*a + b*b + c*c <= range*range;
    }
};

inline bool point(const Text* f, Point& p) {
    return real(f[0], p.x) && real(f[1], p.y) && real(f[2], p.z);
}

inline bool signals(Text line, std::array<Text,5>& f, int& key) {
    if (line.size() > 40 || split(line,f) != 5 || !number(f[0],key) || key <= 0) return false;
    for (size_t i : {1u,2u}) if (f[i] != "-" && f[i] != "0" && f[i] != "1") return false;
    uint32_t station, lamp;
    if (f[3] != "-" && !number(f[3],station)) return false;
    return f[4] == "-" || (number(f[4],lamp) && lamp < 32 && (lamp & 3) != 3 && (!(lamp & 4) || (lamp & 3) == 2));
}

inline std::array<unsigned,4> syncVersion(Text v) {
    std::array<Text,3> f;
    std::array<unsigned,4> out{};
    const auto suffix = v.find("-s");
    if (split(v.substr(0,suffix), f, '.') != 3) return {};
    for (size_t i=0; i<3; ++i) if (!number(f[i],out[i])) return {};
    if (suffix != v.npos && !number(v.substr(suffix+2),out[3])) return {};
    return out;
}

inline bool flight(Text data) {
    std::array<Text,6> f;
    if (data.size() > 84 || split(data,f) != 6) return false;
    float offset = 0, speed = 0;
    for (unsigned i = 0; i < 6; ++i) {
        float v;
        if (!real(f[i], v, 201)) return false;
        (i < 3 ? offset : speed) += v*v;
    }
    return offset <= 16 && speed >= 4 && speed <= 40000;
}

inline bool climate(Text data) {
    std::array<Text,2> f;
    float rain, wind;
    return data.size() <= 24 && split(data,f) == 2 && real(f[0],rain) && real(f[1],wind)
        && rain >= 0 && rain <= 1 && wind >= 0 && wind <= 40;
}

inline bool spin(Text data) {
    std::array<Text,3> f;
    return data.size() <= 36 && split(data,f) == 3 && vehicleComponent(f[0],32.f)
        && vehicleComponent(f[1],32.f) && vehicleComponent(f[2],32.f);
}

inline int position(Text s, Point& p) {
    std::array<Text, 20> f;
    const auto n = split(s, f);
    float v;
    if ((n != 5 && n != 6 && n != 20) || !point(f.data(), p) ||
        !real(f[3], v) || !real(f[4], v, 1000)) return 0;
    if (n == 5) return 5;
    if (n == 6) return (f[5] == "-1" || f[5] == "-2" || f[5] == "-3") ? 6 : 0;
    uint64_t vehicle, time;
    unsigned owner, u;
    int health;
    if (!number(f[5], vehicle) || (vehicle == 0 && f[5] != "0") ||
        !number(f[6], health) || health < 0 || health > 1000000 ||
        !number(f[7], owner) || owner > 2147483647u || !number(f[8], time)) return 0;
    for (size_t i = 9; i < 15; ++i)
        if (!real(f[i], v, i < 12 ? 1000.f : 100000.f)) return 0;
    if (!number(f[15], u)) return 0;
    if (u & 256u) {
        if ((u & 5u) != 5u || !vehicle || owner) return 0;
        for (size_t i = 9; i < 15; ++i)
            if (!vehicleComponent(f[i], i < 12 ? 150.f : 360.f)) return 0;
    }
    return number(f[16], u) && real(f[17], v) && real(f[18], v)
        && number(f[19], u) ? 20 : 0;
}

inline bool population(Text s, Point player, bool traffic) {
    std::array<Text, 24> rows;
    const auto n = split(s, rows, ';');
    if (!n || (traffic && n > 16)) return false;
    std::array<uint16_t, 24> ids{};
    for (size_t i = 0; i < n; ++i) {
        std::array<Text, 19> f;
        const auto count = split(rows[i], f, ',');
        Point p;
        float v;
        if ((traffic ? (count != 9 && count != 13 && count != 16 && count != 19) : count != 7) || !number(f[0], ids[i]) || !model(f[1]) ||
            !point(f.data()+2, p) || !p.nearTo(player, 200) || !real(f[5], v)) return false;
        for (size_t j = 0; j < i; ++j) if (ids[j] == ids[i]) return false;
        for (size_t j = 6; j < (traffic ? 9u : 7u); ++j) if (traffic ? !vehicleComponent(f[j], 150.f) : !real(f[j], v, 1000.f)) return false;
        if (count >= 13) for (size_t j = 9; j < 13; ++j) if (f[j] != "0" && !model(f[j])) return false;
        if (count == 19) for (size_t j=16;j<19;++j) if (!vehicleComponent(f[j],32.f)) return false;
        if (count >= 16) for (size_t j = 13; j < 16; ++j) if (!vehicleComponent(f[j], 360.f)) return false;
    }
    return true;
}

inline bool prop(Text s, Point player) {
    std::array<Text, 11> f;
    Point a, b, angles;
    return split(s, f) == 11 && model(f[0]) && point(f.data()+1, a) &&
        point(f.data()+4, b) && point(f.data()+7, angles) && a.nearTo(player, 200) &&
        b.nearTo(player, 200) && (f[10] == "0" || f[10] == "1");
}

inline bool hash32(Text s) {
    return !s.empty() && s.size() <= 8 && s.find_first_not_of("0123456789abcdefABCDEF") == Text::npos;
}

inline bool appearance(Text s, bool outfit) {
    if (!outfit) {
        const auto tab = s.find('\t');
        if (tab == Text::npos || !hash32(s.substr(0, tab))) return false;
        s.remove_prefix(tab+1);
        if (s.empty()) return true;
    }
    for (int i = 0; i < (outfit ? 96 : 200); ++i) {
        const auto comma = s.find(',');
        const auto item = s.substr(0, comma);
        const auto colon = item.find(':');
        if (outfit) {
            if (colon == Text::npos || !hash32(item.substr(0, colon)) || !hash32(item.substr(colon+1))) return false;
        } else if (!hash32(item)) return false;
        if (comma == Text::npos) return true;
        s.remove_prefix(comma+1);
    }
    return false;
}

struct Combat {
    unsigned current = 0, previous = 0;
    uint64_t changedAt = 0;
    bool alive = false;
    void observe(Text s, uint64_t now) {
        std::array<Text, 20> f;
        unsigned weapon, hp;
        if (split(s, f) != 20 || !number(f[16], weapon) || !number(f[6], hp) || !hp) {
            *this = {};
            return;
        }
        if (current != weapon) {
            previous = current;
            changedAt = now;
            current = weapon;
        }
        alive = true;
    }
    bool matches(unsigned weapon, uint64_t now) const {
        return alive && (weapon == current || (weapon && weapon == previous && now - changedAt <= 500));
    }
};

inline bool hit(Text s, int& victim, int& damage, unsigned& weapon) {
    std::array<Text, 3> f;
    const auto n = split(s, f);
    weapon = 0;
    return n >= 2 && number(f[0], victim) && victim > 0 && number(f[1], damage)
        && damage > 0 && (n == 2 || number(f[2], weapon));
}
}

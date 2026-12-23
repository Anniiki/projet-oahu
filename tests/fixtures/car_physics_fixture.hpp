#pragma once

#include "tdur/crypto/xtea_words.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace tdur::fixtures {

// Synthetic car tables in the observed text layout of the decoded
// TDU_CarPhysicsData and TDU_Rims resources (database.md), written for the
// tests: the original column names and symbols, invented values.
// No value comes from a commercial file. Drive tokens are the layout tokens
// that car_tuning.hpp names.

using Bytes = std::vector<std::byte>;

inline Bytes car_bytes(const std::string& text) {
    Bytes out;
    for (const char c : text)
        out.push_back(std::byte(static_cast<unsigned char>(c)));
    return out;
}

// Column name, symbol, reference token, default value.
struct CarColumn {
    const char* name;
    char symbol;
    const char* reference;
    const char* value;
};

inline const std::vector<CarColumn>& car_columns() {
    static const std::vector<CarColumn> columns{
        {"REF", 'x', "", "900001"},
        {"Car_File_Name", 'u', "", "7001"},
        {"Default_Rims", 'r', "2000", "910001"},
        {"Drive", 'h', "", "55356917"},
        {"GearBox", 'h', "", "4001"},
        {"Displacement", 'i', "", "2900"},
        {"Power_bhp", 'i', "", "210"},
        {"Power_RPM", 'i', "", "6100"},
        {"Torque_Nm", 'i', "", "290"},
        {"Torque_RPM", 'i', "", "4300"},
        {"Red_Line", 'i', "", "7100"},
        {"Nb_Gears", 'i', "", "6"},
        {"Final_Drive_Ratio", 'f', "", "3,8"},
        {"Gear_ratio_1", 'f', "", "3,2"},
        {"Gear_ratio_2", 'f', "", "2,0"},
        {"Gear_ratio_3", 'f', "", "1,4"},
        {"Gear_ratio_4", 'f', "", "1,05"},
        {"Gear_ratio_5", 'f', "", "0,82"},
        {"Gear_ratio_6", 'f', "", "0,68"},
        {"Gear_ratio_7", 'f', "", "0"},
        {"Brakes_Dim_Front", 'i', "", "320"},
        {"Brakes_Dim_Rear", 'i', "", "280"},
        {"Width", 'i', "", "1800"},
        {"Lenght", 'i', "", "4310"},
        {"Height", 'i', "", "1300"},
        {"Track_Front", 'i', "", "1500"},
        {"Track_Back", 'i', "", "1490"},
        {"WheelBase", 'i', "", "2500"},
        {"OverHang_Front", 'i', "", "900"},
        {"OverHang_Rear", 'i', "", "900"},
        {"Weight_Kg", 'i', "", "1250"},
        {"Ride_Height_Front", 'i', "", "150"},
        {"Ride_Height_Rear", 'i', "", "155"},
        {"Ride_Height_Max_Front", 'i', "", "300"},
        {"Ride_Height_Max_Rear", 'i', "", "310"},
        {"Suspension_Lenght_Front", 'i', "", "110"},
        {"Suspension_Lenght_Rear", 'i', "", "120"},
        {"Suspension_Rate_Front", 'i', "", "70"},
        {"Suspension_Rate_Rear", 'i', "", "72"},
        {"Damper_Rate_Front", 'i', "", "66"},
        {"Damper_Rate_Rear", 'i', "", "68"},
        {"Engine_Inertia", 'i', "", "40"},
        {"Gearbox_Inertia", 'i', "", "10"},
        {"Gravity_Center_Length", 'i', "", "52"},
        {"Gravity_Center_Height", 'i', "", "0"},
        {"Cx_Length", 'f', "", "0,35"},
        {"Cx_Height", 'f', "", "0,5"},
        {"SteerLock", 'i', "", "40"},
        {"Transmission_Primacy", 'i', "", "0"},
        {"Brake_Balance", 'i', "", "58"},
        {"Ignition_RPM", 'f', "", "2000"},
        {"Acceleration_0_100_kmh", 'f', "", "6,1"},
        {"Top_Speed_kmh", 'f', "", "240"},
        {"Braking_100_0_kmh", 'f', "", "110"},
        {"t0_to_1000m_sec", 'f', "", "26,1"},
        {"coef_grip", 'i', "", "990"},
        {"coef_overturning", 'i', "", "98"},
        {"coef_accel", 'i', "", "91"},
        {"coef_brake", 'i', "", "117"},
        {"Handling", 'i', "", "70"},
        {"coef_suspension", 'i', "", "101"},
        {"coef_sharpness", 'i', "", "102"},
        {"Camera", 'i', "", "901"},
        {"ID_Car", 'i', "", "501"},
    };
    return columns;
}

// Cells that differ from the defaults, by column name.
using CarRow = std::map<std::string, std::string>;

inline std::string car_table(const std::vector<CarRow>& rows,
                             const std::vector<std::string>& drop = {}) {
    std::string text = "// TDU_CarPhysicsData.db\r\r\n// synthetic\r\r\n"
                       "{TDU_CarPhysicsData} 1000\r\r\n";
    std::vector<const CarColumn*> used;
    for (const auto& column : car_columns()) {
        bool dropped = false;
        for (const auto& name : drop)
            dropped = dropped || name == column.name;
        if (dropped)
            continue;
        used.push_back(&column);
        text += '{';
        text += column.name;
        text += "} ";
        text += column.symbol;
        if (*column.reference) {
            text += ' ';
            text += column.reference;
        }
        text += "\r\r\n";
    }
    text += "// items: " + std::to_string(rows.size()) + "\r\r\n";
    for (const auto& row : rows) {
        for (const auto* column : used) {
            const auto found = row.find(column->name);
            text += found == row.end() ? column->value : found->second;
            text += ';';
        }
        text += "\r\r\n";
    }
    return text;
}

struct RimRowValues {
    std::string reference;
    std::array<int, 6> sizes; // Front width, height, diameter, then rear.
};

inline std::string rims_table(const std::vector<RimRowValues>& rows) {
    std::string text = "// TDU_Rims.db\r\r\n{TDU_Rims} 2000\r\r\n{REF} x\r\r\n"
                       "{Largeur_Front} i\r\r\n{Hauteur_Front} i\r\r\n"
                       "{Diameter_Front} i\r\r\n{Largeur_Rear} i\r\r\n"
                       "{Hauteur_Rear} i\r\r\n{Diameter_Rear} i\r\r\n";
    text += "// items: " + std::to_string(rows.size()) + "\r\r\n";
    for (const auto& row : rows) {
        text += row.reference + ';';
        for (const int size : row.sizes)
            text += std::to_string(size) + ';';
        text += "\r\r\n";
    }
    return text;
}

// A synthetic constant, unrelated to the game's.
inline constexpr std::array<std::uint32_t, 4> SyntheticKey{
    0x01234567u, 0x89abcdefu, 0x0f1e2d3cu, 0x4b5a6978u};

inline void put_u32(Bytes& out, std::size_t at, std::uint32_t value) {
    for (std::size_t i = 0; i < 4; ++i)
        out[at + i] = std::byte((value >> (8 * i)) & 0xffu);
}

inline std::uint32_t get_u32(const Bytes& in, std::size_t at) {
    std::uint32_t value = 0;
    for (std::size_t i = 0; i < 4; ++i)
        value |= std::to_integer<std::uint32_t>(in[at + i]) << (8 * i);
    return value;
}

// Plaintext of a torque curve: count, (rad/s, N m) pairs, trailing bytes.
inline Bytes curve_plaintext(const std::vector<std::pair<float, float>>& points,
                             std::size_t trailing = 0,
                             std::uint32_t count_override = 0) {
    Bytes out(4 + points.size() * 8 + trailing, std::byte{0x5a});
    put_u32(out, 0,
            count_override ? count_override : std::uint32_t(points.size()));
    for (std::size_t i = 0; i < points.size(); ++i) {
        put_u32(out, 4 + i * 8, std::bit_cast<std::uint32_t>(points[i].first));
        put_u32(out, 8 + i * 8, std::bit_cast<std::uint32_t>(points[i].second));
    }
    return out;
}

// The database resource encoding (database.md): an 8-byte initial block,
// then XTEA blocks chained by CBC. Plaintext padded to whole blocks.
inline Bytes encode_resource(Bytes plain,
                             const std::array<std::uint32_t, 4>& key,
                             std::uint32_t iv0 = 0x11223344u,
                             std::uint32_t iv1 = 0x55667788u) {
    while (plain.size() % 8 != 0)
        plain.push_back(std::byte{0});
    Bytes out(plain.size() + 8);
    put_u32(out, 0, iv0);
    put_u32(out, 4, iv1);
    for (std::size_t at = 0; at < plain.size(); at += 8) {
        const crypto::XteaWords words{get_u32(plain, at) ^ get_u32(out, at),
                                      get_u32(plain, at + 4) ^
                                          get_u32(out, at + 4)};
        const auto encoded = crypto::encrypt_xtea_words(words, key);
        put_u32(out, at + 8, encoded[0]);
        put_u32(out, at + 12, encoded[1]);
    }
    return out;
}

// Bitwise CRC accumulator of the KNAB sections (bank_archive.md), stored
// without the final XOR; independent of the production reader's table.
inline std::uint32_t knab_checksum(const std::byte* bytes, std::size_t size) {
    std::uint32_t value = 0xffffffffu;
    for (std::size_t i = 0; i < size; ++i) {
        value ^= std::to_integer<std::uint32_t>(bytes[i]);
        for (unsigned bit = 0; bit < 8; ++bit)
            value = (value >> 1) ^ ((value & 1u) ? 0xedb88320u : 0u);
    }
    return value;
}

// A synthetic KNAB bank of the observed layout: one root directory, one
// extension group per member (".btrq"...), then the members' bytes.
struct BankMember {
    std::string stem;
    std::string extension; // With its dot.
    Bytes bytes;
};
inline Bytes bank_of(const std::vector<BankMember>& members) {
    const std::size_t n = members.size();
    Bytes names;
    const auto text = [&](const std::string& value) {
        for (const char c : value)
            names.push_back(std::byte(static_cast<unsigned char>(c)));
    };
    names.push_back(std::byte(256u - 2u));
    names.push_back(std::byte(n));
    text("C:");
    for (const auto& member : members) {
        names.push_back(std::byte(256u - member.extension.size()));
        names.push_back(std::byte{1});
        text(member.extension);
        names.push_back(std::byte(member.stem.size()));
        text(member.stem);
    }
    names.push_back(std::byte{});
    const std::size_t records = 72;
    const std::size_t types = records + 8 + (n + 1) * 16;
    const std::size_t name_section = types + 8 + n * 4;
    const std::size_t order = name_section + 8 + names.size();
    const std::size_t data = (order + 8 + n + 15) & ~std::size_t{15};
    std::size_t length = data;
    for (const auto& member : members)
        length += member.bytes.size();
    Bytes out(length);
    put_u32(out, 0, 64);
    put_u32(out, 8, 0x42414e4bu);
    put_u32(out, 24, std::uint32_t(length));
    put_u32(out, 32, std::uint32_t(n));
    put_u32(out, 36, 16);
    put_u32(out, 40, std::uint32_t(n));
    put_u32(out, 44, 2006);
    put_u32(out, 48, std::uint32_t(records));
    put_u32(out, 52, std::uint32_t(types));
    put_u32(out, 56, std::uint32_t(name_section));
    put_u32(out, 60, std::uint32_t(order));
    put_u32(out, 68, std::uint32_t(data));
    put_u32(out, records, std::uint32_t((n + 1) * 16));
    put_u32(out, types, std::uint32_t(n * 4));
    put_u32(out, name_section, std::uint32_t(names.size()));
    put_u32(out, order, std::uint32_t(n));
    std::copy(names.begin(), names.end(), out.begin() + name_section + 8);
    std::size_t cursor = data;
    for (std::size_t i = 0; i < n; ++i) {
        put_u32(out, records + 8 + i * 16, std::uint32_t(cursor));
        put_u32(out, records + 12 + i * 16,
                std::uint32_t(members[i].bytes.size()));
        out[order + 8 + i] = std::byte(i);
        std::copy(members[i].bytes.begin(), members[i].bytes.end(),
                  out.begin() + cursor);
        cursor += members[i].bytes.size();
    }
    put_u32(out, records + 8 + n * 16, std::uint32_t(cursor));
    for (const std::size_t section :
         {std::size_t{0}, records, types, name_section, order})
        put_u32(out, section + 4,
                knab_checksum(out.data() + section + 8, get_u32(out, section)));
    return out;
}

// A synthetic torque curve, rising then falling, peak 300 N m at 450 rad/s.
inline std::vector<std::pair<float, float>> synthetic_curve() {
    return {{0.0f, 60.0f},    {150.0f, 200.0f}, {300.0f, 280.0f},
            {450.0f, 300.0f}, {600.0f, 270.0f}, {700.0f, 220.0f},
            {800.0f, 0.0f}};
}

} // namespace tdur::fixtures

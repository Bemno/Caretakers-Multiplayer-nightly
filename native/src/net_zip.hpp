// Zip files (deflate through zlib, no zip64), for reports, mod packs and the Linux update.
#pragma once

#include "../vendor/zlib/zlib.h"
#include "net_util.hpp"

namespace coopsync::net
{
    class ZipWriter
    {
        std::string m_out, m_index;
        uint16_t m_count = 0;

        static void put(std::string& s, uint32_t v, int bytes) { for (int i = 0; i < bytes; ++i) s += static_cast<char>(v >> (8 * i) & 0xFF); }

      public:
        void add(const std::string& name, std::string_view data)
        {
            z_stream z{};
            if (deflateInit2(&z, 6, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK) throw std::runtime_error("deflate");
            std::string packed(deflateBound(&z, static_cast<uLong>(data.size())), '\0');
            z.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(data.data()));
            z.avail_in = static_cast<uInt>(data.size());
            z.next_out = reinterpret_cast<Bytef*>(packed.data());
            z.avail_out = static_cast<uInt>(packed.size());
            const int r = deflate(&z, Z_FINISH);
            packed.resize(z.total_out);
            deflateEnd(&z);
            if (r != Z_STREAM_END) throw std::runtime_error("deflate");
            const auto crc = static_cast<uint32_t>(crc32(0, reinterpret_cast<const Bytef*>(data.data()), static_cast<uInt>(data.size())));
            std::string head;
            const time_t now = time(nullptr);
            tm t{};
            localtime_s(&t, &now);
            put(head, 20, 2);       // version needed
            put(head, 0x800, 2);    // names in UTF-8
            put(head, 8, 2);        // deflate
            put(head, static_cast<uint32_t>(t.tm_hour << 11 | t.tm_min << 5 | t.tm_sec / 2), 2);
            put(head, static_cast<uint32_t>((t.tm_year - 80) << 9 | (t.tm_mon + 1) << 5 | t.tm_mday), 2);
            put(head, crc, 4);
            put(head, static_cast<uint32_t>(packed.size()), 4);
            put(head, static_cast<uint32_t>(data.size()), 4);
            put(head, static_cast<uint32_t>(name.size()), 2);
            put(head, 0, 2);
            const auto at = static_cast<uint32_t>(m_out.size());
            m_out += "PK\3\4" + head + name + packed;
            m_index += "PK\1\2";
            put(m_index, 20, 2);
            m_index += head;
            put(m_index, 0, 2);     // comment
            put(m_index, 0, 2);     // disk
            put(m_index, 0, 2);
            put(m_index, 0, 4);     // attributes
            put(m_index, at, 4);
            m_index += name;
            ++m_count;
        }
        std::string finish()
        {
            const auto at = static_cast<uint32_t>(m_out.size());
            m_out += m_index;
            m_out += "PK\5\6";
            put(m_out, 0, 4);
            put(m_out, m_count, 2);
            put(m_out, m_count, 2);
            put(m_out, static_cast<uint32_t>(m_index.size()), 4);
            put(m_out, at, 4);
            put(m_out, 0, 2);
            return std::move(m_out);
        }
    };

    class ZipReader
    {
        std::string m_data;
        uint32_t get(size_t at, int bytes) const
        {
            if (at + static_cast<size_t>(bytes) > m_data.size()) throw std::runtime_error("broken zip");
            uint32_t v = 0;
            for (int i = 0; i < bytes; ++i) v |= static_cast<uint32_t>(static_cast<unsigned char>(m_data[at + static_cast<size_t>(i)])) << (8 * i);
            return v;
        }

      public:
        struct Entry { std::string name; uint32_t method, crc, packed, size, at; bool dir; };
        std::vector<Entry> entries;

        explicit ZipReader(std::string data) : m_data(std::move(data))
        {
            const auto end = m_data.rfind("PK\5\6");
            if (end == std::string::npos) throw std::runtime_error("not a zip file");
            size_t at = get(end + 16, 4);
            for (uint32_t n = get(end + 10, 2); n; --n)
            {
                if (get(at, 4) != 0x02014b50) throw std::runtime_error("broken zip");
                const uint32_t len = get(at + 28, 2);
                if (at + 46 + len > m_data.size()) throw std::runtime_error("broken zip");
                Entry e{m_data.substr(at + 46, len), get(at + 10, 2), get(at + 16, 4), get(at + 20, 4), get(at + 24, 4), get(at + 42, 4), false};
                e.dir = e.name.ends_with('/');
                at += 46 + len + get(at + 30, 2) + get(at + 32, 2);
                entries.push_back(std::move(e));
            }
        }
        std::string read(const Entry& e) const
        {
            if (get(e.at, 4) != 0x04034b50) throw std::runtime_error("broken zip");
            const size_t from = size_t{e.at} + 30 + get(e.at + 26, 2) + get(e.at + 28, 2);
            if (from + e.packed > m_data.size()) throw std::runtime_error("broken zip");
            const std::string_view packed{m_data.data() + from, e.packed};
            std::string out;
            if (e.method == 0) out = packed;
            else if (e.method == 8)
            {
                // Deflate packs 1032 to 1 at best: a broken or hostile zip that says more would take gigabytes.
                if (e.size > size_t{e.packed} * 1032 + 64) throw std::runtime_error("broken zip");
                out.resize(size_t{e.size} + 1); // one more: a member longer than it says is caught
                z_stream z{};
                if (inflateInit2(&z, -MAX_WBITS) != Z_OK) throw std::runtime_error("inflate");
                z.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(packed.data()));
                z.avail_in = static_cast<uInt>(packed.size());
                z.next_out = reinterpret_cast<Bytef*>(out.data());
                z.avail_out = static_cast<uInt>(out.size());
                const int r = inflate(&z, Z_FINISH);
                out.resize(z.total_out);
                inflateEnd(&z);
                if (r != Z_STREAM_END) throw std::runtime_error("broken zip");
            }
            else throw std::runtime_error("unknown zip method");
            if (out.size() != e.size || crc32(0, reinterpret_cast<const Bytef*>(out.data()), static_cast<uInt>(out.size())) != e.crc) throw std::runtime_error("broken zip");
            return out;
        }
    };
} // namespace coopsync::net

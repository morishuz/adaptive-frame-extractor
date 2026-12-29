#include "frame_extractor/metadata.hpp"
#include "exif_writer.hpp"
#include "metadata_readers.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstring>
#include <sstream>
#include <string_view>
#include <vector>

namespace fe = frame_extractor;
using Catch::Approx;
using namespace std::chrono;
using Bytes = std::vector<std::uint8_t>;

namespace {
Bytes varint(std::uint64_t value) {
  Bytes out;
  do {
    std::uint8_t byte = value & 0x7FU;
    value >>= 7U;
    out.push_back(value != 0U ? static_cast<std::uint8_t>(byte | 0x80U) : byte);
  } while (value != 0U);
  return out;
}

Bytes concat(std::initializer_list<Bytes> parts) {
  Bytes out;
  for (const auto& part : parts) {
    out.insert(out.end(), part.begin(), part.end());
  }
  return out;
}

Bytes key(std::uint32_t number, int wire) { return varint((number << 3U) | static_cast<unsigned>(wire)); }
Bytes lengthDelimited(std::uint32_t number, const Bytes& body) {
  return concat({key(number, 2), varint(body.size()), body});
}
Bytes text(std::uint32_t number, const std::string& value) {
  return lengthDelimited(number, Bytes{value.begin(), value.end()});
}
Bytes number(std::uint32_t field, std::uint64_t value) { return concat({key(field, 0), varint(value)}); }
Bytes real(std::uint32_t field, double value) {
  Bytes raw(8);
  std::memcpy(raw.data(), &value, 8);
  return concat({key(field, 1), raw});
}

// A Mini 5 Pro style sample: GPS message at 3-3-4-1, altitude in mm at 3-3-4-2.
Bytes miniSample(double latitude, double longitude, std::int64_t altitude_mm, bool with_time = true) {
  const Bytes gps = lengthDelimited(1, concat({number(1, 1), real(2, latitude), real(3, longitude)}));
  Bytes position = concat({gps, number(2, static_cast<std::uint64_t>(altitude_mm))});
  if (with_time) {
    position = concat({position, lengthDelimited(6, text(1, "2026-12-01 13:36:06.546"))});
  }
  const Bytes header = lengthDelimited(
      1,
      lengthDelimited(
          1, concat({text(1, "dvtm_Mini5Pro.proto"), text(5, "SERIAL123"), text(10, "FC9313")})));
  const Bytes body = lengthDelimited(
      3, concat({lengthDelimited(1, number(1, 47745)), lengthDelimited(3, lengthDelimited(4, position))}));
  return concat({header, body});
}

Bytes words(std::initializer_list<std::int32_t> values) {
  Bytes out;
  for (const auto value : values) {
    for (int shift : {24, 16, 8, 0}) {
      out.push_back(static_cast<std::uint8_t>(static_cast<std::uint32_t>(value) >> shift));
    }
  }
  return out;
}

Bytes record(std::string_view name, char type, std::uint8_t size, const Bytes& data) {
  Bytes out{name.begin(), name.end()};
  out.insert(out.end(), {static_cast<std::uint8_t>(type), size, 0,
                         static_cast<std::uint8_t>(data.size() / size)});
  out.insert(out.end(), data.begin(), data.end());
  while (out.size() % 4) out.push_back(0);
  return out;
}

Bytes device(const Bytes& stream) {
  return record("DEVC", 0, 1, concat({
      record("DVNM", 'c', 1, {'H','E','R','O','9'}), record("STRM", 0, 1, stream)}));
}

Bytes gps5(int fix, std::string_view time, const Bytes& positions = words({
    510000000, -12000000, 7500, 0, 0, 510000010, -12000030, 8000, 0, 0})) {
  return device(concat({
      record("GPSF", 'L', 4, words({fix})),
      record("GPSU", 'U', 16, Bytes{time.begin(), time.end()}),
      record("SCAL", 'l', 4, words({10000000,10000000,1000,1000,100})),
      record("GPS5", 'l', 20, positions)}));
}

}  // namespace

TEST_CASE("DJI packets preserve model, signed altitude and GPS time only within their intervals") {
  fe::detail::DjiReader reader;
  fe::MetadataTrack track;
  reader.read(miniSample(-35.125, 123.5, -3210), 4, 0.04, track);
  reader.read(miniSample(0, 0, 0, false), 4.04, 0.04, track);
  reader.read(Bytes{0x1a, 0xff}, 4.08, 0.04, track);
  const auto sample = track.at(4);
  REQUIRE(sample.gps);
  CHECK(sample.gps->latitude == Approx(-35.125));
  CHECK(sample.gps->longitude == Approx(123.5));
  CHECK(sample.gps->altitude_m == -3.21);
  REQUIRE(sample.captured);
  CHECK(sample.captured->utc);
  CHECK(sample.captured->time == sys_days{year{2026}/12/1} + 13h + 36min + 6s + 546ms);
  CHECK(track.at(4.04).model == "FC9313");
  CHECK_FALSE(track.at(4.04).gps);
  CHECK_FALSE(track.at(4.08).gps);
  CHECK_FALSE(track.at(std::nullopt).gps);
}

TEST_CASE("SRT cues respect nonzero video start, millisecond rounding and gaps") {
  std::istringstream input{
      "1\r\n00:00:00,000 --> 00:00:00,033\r\n"
      "2026-11-04 08:32:12.345\r\n"
      "[latitude: 45] [longitude: -3] [rel_alt: 60 abs_alt: 100.125]\r\n\r\n"
      "2\n00:00:00,033 --> 00:00:00,067\n[latitude: 0] [longitude: 0]\n\n"
      "3\n00:00:00,067 --> 00:00:00,100\n[latitude: -5] [longtitude: 8] [rel_alt: 2]\n"};
  const auto track = fe::detail::readDjiSrt(input, 2, nullptr);
  CHECK(track.at(0).empty());
  const auto first = track.at(2);
  REQUIRE(first.gps);
  CHECK(first.gps->altitude_m == 100.125);
  REQUIRE(first.captured);
  CHECK_FALSE(first.captured->utc);
  CHECK(first.captured->time == sys_days{year{2026}/11/4} + 8h + 32min + 12s + 345ms);
  CHECK(track.at(2 + 1.0/30).empty());
  const auto third = track.at(2 + 2.0/30);
  REQUIRE(third.gps);
  CHECK(third.gps->latitude == -5);
  CHECK_FALSE(third.gps->altitude_m);
  CHECK(track.at(2.1).empty());
  CHECK(track.at(99).empty());
}

TEST_CASE("DJI SRT accepts structured fields and rejects ambiguous coordinates and prose") {
  const auto parse = [](const std::string& fields) {
    std::istringstream input{"1\n00:00:00,000 --> 00:00:01,000\n" + fields + "\n"};
    return fe::detail::readDjiSrt(input, 0, nullptr).at(0);
  };
  CHECK_FALSE(parse("The latitude: 45 and longitude: 12 are clues.").gps);
  CHECK_FALSE(parse("[latitude: 51,491] [longitude: -7,852]").gps);
  CHECK_FALSE(parse("[latitude: 51.491] [longitude: -7.852 west]").gps);
  CHECK_FALSE(parse("[latitude: 51.491] [longitude: -7.852").gps);
  const auto sample = parse("<font>[latitude : 51.491] [longitude : -7.852] [abs_alt: 9,2]</font>");
  REQUIRE(sample.gps);
  CHECK(sample.gps->latitude == Approx(51.491));
  CHECK(sample.gps->longitude == Approx(-7.852));
  CHECK_FALSE(sample.gps->altitude_m);

  std::istringstream overlap{
      "1\n00:00:00,000 --> 00:00:02,000\n[latitude: 10] [longitude: 45]\n\n"
      "2\n00:00:01,000 --> 00:00:02,000\n[latitude: 10,3] [longitude: 45,2]\n"};
  const auto track = fe::detail::readDjiSrt(overlap, 0, nullptr);
  CHECK(track.at(0).gps);
  CHECK_FALSE(track.at(1).gps);
}

TEST_CASE("GoPro GPS5 distinguishes 2D, 3D and lost fixes and timestamps frames within a packet") {
  fe::MetadataTrack track;
  fe::detail::readGoPro(gps5(0, "260401000000.000"), 0, 1, track);
  fe::detail::readGoPro(gps5(2, "260401115959.050"), 2, 1, track);
  fe::detail::readGoPro(gps5(3, "260401120000.050"), 3, 1, track);
  CHECK(track.at(0).model == "HERO9");
  CHECK_FALSE(track.at(0).gps);
  CHECK_FALSE(track.at(1.9).gps);
  const auto two = track.at(2);
  REQUIRE(two.gps);
  CHECK_FALSE(two.gps->altitude_m);
  CHECK(two.gps->longitude == Approx(-1.2));
  const auto three = track.at(3.52);
  REQUIRE(three.gps);
  CHECK(three.gps->altitude_m == 8);
  CHECK(three.gps->latitude == Approx(51.000001));
  REQUIRE(three.captured);
  CHECK(three.captured->utc);
  CHECK(three.captured->time == sys_days{year{2026}/4/1} + 12h + 570ms);
  CHECK_FALSE(track.at(4).gps);
}

TEST_CASE("GPS5 capture time follows video timestamps through GPS clock jumps and lost fixes") {
  fe::MetadataTrack track;
  const auto read = [&](double start, int fix, std::string_view time) {
    fe::detail::readGoPro(gps5(fix, time), start, 1, track);
  };
  const auto invalid = gps5(3, "260401000000.000", words({0,0,0,0,0}));
  fe::detail::readGoPro(invalid, 114, 1, track);
  read(115, 0, "260401000000.000");
  read(116, 3, "260401120000.099");
  read(117, 3, "260401120001.199");
  read(118, 3, "260401120002.099");
  read(119, 0, "260401120003.099");
  read(120, 2, "260401120004.199");
  const auto origin = sys_days{year{2026}/4/1} + 12h + 99ms;
  for (int i : {0, 49, 50, 99, 100, 200}) {
    CAPTURE(i);
    const auto sample = track.at(116 + i / 50.0);
    REQUIRE(sample.captured);
    CHECK(sample.captured->time == origin + i * 20ms);
    REQUIRE(sample.gps);
    CHECK(sample.gps->latitude == Approx(i % 50 < 25 ? 51.0 : 51.000001).epsilon(1e-10));
  }
  CHECK_FALSE(track.at(114).gps);
  CHECK_FALSE(track.at(115).captured);
  CHECK_FALSE(track.at(119).gps);
  REQUIRE(track.at(120).gps);
  CHECK_FALSE(track.at(120).gps->altitude_m);
}

TEST_CASE("an overlapping DJI cue without GPS ends the previous fix and retains camera time") {
  std::istringstream input{
      "1\n00:00:00,000 --> 00:00:02,000\n[latitude: 10] [longitude: 45]\n\n"
      "2\n00:00:01,000 --> 00:00:02,000\nSrtCnt : 2, DiffTime : 33ms\n"
      "2019-06-02 10:31:22,345,678\n[latitude: 0] [longitude: 0]\n"};
  const auto track = fe::detail::readDjiSrt(input, 0, nullptr);
  CHECK(track.at(0.9).gps);
  const auto frame = track.at(1);
  CHECK_FALSE(frame.gps);
  REQUIRE(frame.captured);
  CHECK_FALSE(frame.captured->utc);
  CHECK(frame.captured->time == sys_days{year{2019}/6/2} + 10h + 31min + 22s + 345ms);
}

TEST_CASE("camera metadata can identify the camera and timestamp a frame without a location") {
  fe::MetadataTrack track;
  track.setModel("iPhone 13 Pro");
  track.add(3, 5, {}, fe::detail::parseCaptureTime("2026-03-01T03:00:00+0700", false));
  const auto frame = track.at(3.017);
  CHECK(frame.model == "iPhone 13 Pro");
  CHECK_FALSE(frame.gps);
  REQUIRE(frame.captured);
  CHECK(frame.captured->utc);
  CHECK(frame.captured->time == sys_days{year{2026}/2/28} + 20h + 17ms);
  const auto exif = fe::detail::encodeExif(frame);
  const std::string bytes{exif.begin(), exif.end()};
  CHECK(bytes.find("iPhone 13 Pro") != std::string::npos);
  CHECK(bytes.find("2026:02:28 20:00:00") != std::string::npos);
  CHECK(bytes.find("+00:00") != std::string::npos);
  CHECK_FALSE(track.at(5).captured);
  CHECK_FALSE(track.at(std::nullopt).captured);
}

TEST_CASE("GoPro GPS9 uses per-reading fix flags and date, and skips truncated packets") {
  auto packet = device(concat({
      record("SCAL", 'l', 4, words({100,100,100,1,1,1,1000,100,1})),
      record("GPS9", 'l', 36, words({5000,-300,120,0,0,1,1500,9,0,
                                     5500,-310,130,0,0,1,2000,9,3}))}));
  fe::MetadataTrack track;
  fe::detail::readGoPro(packet, 0, 1, track);
  CHECK_FALSE(track.at(0).gps);
  const auto valid = track.at(0.5);
  REQUIRE(valid.gps);
  CHECK(valid.gps->longitude == Approx(-3.1));
  REQUIRE(valid.captured);
  CHECK(valid.captured->time == sys_days{year{2000}/1/2} + 2s);
  const auto legacy = device(concat({
      record("GPSF", 'L', 4, words({3})),
      record("SCAL", 'l', 4, words({100,100,100,1,1})),
      record("GPS5", 'l', 20, words({100,200,300,0,0}))}));
  for (const auto& both : {concat({legacy, packet}), concat({packet, legacy})}) {
    fe::MetadataTrack combined;
    fe::detail::readGoPro(both, 0, 1, combined);
    CHECK_FALSE(combined.at(0).gps);
    REQUIRE(combined.at(0.5).gps);
    CHECK(combined.at(0.5).gps->longitude == Approx(-3.1));
  }
  packet.pop_back();
  fe::detail::readGoPro(packet, 1, 1, track);
  CHECK_FALSE(track.at(1.5).gps);
}

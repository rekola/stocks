#include "TestFramework.h"

#include "DownloadMeter.h"

TEST(a_meter_reads_the_rate_over_its_window) {
  DownloadMeter m(2.0);
  CHECK(m.rate() == 0);
  m.sample(0, 10.0);
  m.sample(1000, 11.0);
  CHECK(m.rate() == 1000);
  m.sample(1000, 12.0);
  m.sample(1000, 13.5);  // the first readings are out of the window now
  CHECK(m.rate() < 400 && m.total() == 1000);
  m.sample(1000, 20.0);
  CHECK(m.rate() == 0);
}

TEST(byte_counts_read_in_decimal_units) {
  CHECK(byteCountText(0) == "0 B");
  CHECK(byteCountText(999) == "999 B");
  CHECK(byteCountText(1200) == "1.20 kB");
  CHECK(byteCountText(45600) == "45.6 kB");
  CHECK(byteCountText(340e6) == "340 MB");
  CHECK(byteCountText(2.5e12) == "2.50 TB");
  DownloadMeter m;
  m.sample(5000000, 1.0);
  CHECK(downloadText(m) == "Down: 0 B/s, 5.00 MB in all");
}

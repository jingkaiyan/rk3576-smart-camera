#include "roi_monitor.hpp"
#include <iostream>
#include <limits>
#include <stdexcept>

void require(bool value, const char* message)
{
    if (!value)
    {
        throw std::runtime_error(message);
    }
}

int main()
{
    try
    {
        rkrobot::RoiMonitor roi;
        const std::vector<rkrobot::Detection> inside{{.3f, .3f, .2f, .2f, .9f, 0}};
        require(!roi.snapshot().enabled, "ROI must be opt-in");
        require(!roi.configure({0, 0, 2, 1}), "Out-of-bounds region accepted");
        require(!roi.configure({0, 0, std::numeric_limits<double>::quiet_NaN(), 1}),
                "NaN region accepted");
        roi.set_enabled(true);
        roi.observe(1, 0, inside, 1000);
        roi.observe(1, 500, inside, 1500);
        require(!roi.snapshot().occupied, "Repeated frame satisfied dwell");
        roi.observe(2, 0, inside, 1250);
        roi.observe(3, 0, inside, 1500);
        require(roi.snapshot().entered == 1 && roi.snapshot().occupied,
                "Continuous presence did not enter");
        roi.observe(4, 0, {}, 1600);
        roi.observe(5, 0, inside, 1800);
        require(roi.snapshot().occupied && roi.snapshot().left == 0, "Brief miss caused leave");
        roi.observe(6, 0, {}, 1900);
        roi.observe(7, 0, {}, 2300);
        roi.observe(8, 0, {}, 2700);
        require(roi.snapshot().left == 1 && !roi.snapshot().occupied,
                "Continuous absence did not leave");
        roi.observe(9, 0, inside, 2800);
        roi.observe(10, 0, inside, 3100);
        roi.observe(11, 0, inside, 3400);
        require(roi.snapshot().entered == 2, "Second entry missing");
        roi.observe(11, 501, inside, 3901);
        require(roi.snapshot().phase == "Waiting" && roi.snapshot().left == 1,
                "Stale detection generated leave or retained occupancy");
        roi.observe(12, 0, inside, 4000);
        roi.observe(13, 0, inside, 4700);
        require(!roi.snapshot().occupied, "Long inference gap satisfied dwell");
        roi.unavailable();
        auto other = inside;
        other[0].category = 2;
        roi.observe(1, 0, other, 5000);
        require(roi.snapshot().people == 0, "Non-person entered region");
        other[0].category = 0;
        other[0].x = .85f;
        other[0].width = .1f;
        roi.observe(2, 0, other, 5100);
        require(roi.snapshot().people == 0, "Outside center entered region");
        roi.observe(3, 0, inside, 5200);
        require(roi.configure({0, 0, 1, 1}) && roi.snapshot().phase == "Waiting",
                "Changing region retained a candidate");
        roi.set_enabled(false);
        roi.observe(4, 0, inside, 6000);
        require(roi.snapshot().phase == "Disabled", "Disabled ROI consumed detections");
        std::cout << "PASS ROI dwell, repeat/stale/gap isolation, category and configuration\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

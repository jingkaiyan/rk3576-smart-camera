package collect

import (
	"os"
	"path/filepath"
	"strconv"
	"strings"
)

// Hardware identity comes from the running kernel, never from the board hostname.
func SoCName() string {
	raw, _ := os.ReadFile("/proc/device-tree/compatible")
	for _, compatible := range strings.Split(string(raw), "\x00") {
		if strings.HasPrefix(compatible, "rockchip,rk") {
			value := strings.TrimPrefix(compatible, "rockchip,")
			if !strings.Contains(value, "-") {
				return strings.ToUpper(value)
			}
		}
	}
	return "Rockchip"
}

func clusterFromMIDR(raw string) string {
	value, err := strconv.ParseUint(strings.TrimSpace(raw), 0, 64)
	if err != nil {
		return "CPU"
	}
	switch (value >> 4) & 0xfff {
	case 0xd03:
		return "A53"
	case 0xd08:
		return "A72"
	case 0xd05:
		return "A55"
	case 0xd0b:
		return "A76"
	}
	return "CPU"
}

func cpuCluster(index int) string {
	raw, _ := os.ReadFile("/sys/devices/system/cpu/cpu" + strconv.Itoa(index) + "/regs/identification/midr_el1")
	return clusterFromMIDR(string(raw))
}

func findDevfreq(pattern, fallback string) string {
	paths, _ := filepath.Glob("/sys/class/devfreq/" + pattern)
	if len(paths) > 0 {
		return paths[0]
	}
	return fallback
}

func gpuName() string {
	if SoCName() == "RK3576" {
		return "Mali-G52"
	}
	if SoCName() == "RK3588" || SoCName() == "RK3588S" {
		return "Mali-G610"
	}
	return "Mali GPU"
}

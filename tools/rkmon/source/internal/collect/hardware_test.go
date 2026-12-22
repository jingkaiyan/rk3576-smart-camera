package collect

import "testing"

func TestClusterFromMIDR(t *testing.T) {
	for raw, want := range map[string]string{
		"0x00000000410fd034": "A53", "0x00000000411fd080": "A72",
		"0x410fd050": "A55", "0x410fd0b0": "A76", "": "CPU",
	} {
		if got := clusterFromMIDR(raw); got != want {
			t.Errorf("%s: got %s, want %s", raw, got, want)
		}
	}
}

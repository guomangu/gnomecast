package main
import ("encoding/json";"errors")
type route struct{Protocol string; AudioOnly bool}
type request struct {
	V                          int
	ID, Op, Session, Interface string
	Generation                 uint64
	Route                      route
	PIN                        string
	Source                     sourceSpec
}

type sourceSpec struct {
	Kind, Path string
	Node       uint32
	Audio      *bool
	AudioTrack int  `json:"audio_track,omitempty"`
	Fill       bool `json:"fill,omitempty"`
}

// A pointer to bool would conflate an absent property with explicit null.
func (s *sourceSpec) UnmarshalJSON(data []byte) error {
	type plain sourceSpec
	var wire struct {
		plain
		AudioTrack json.RawMessage `json:"audio_track"`
		Fill       json.RawMessage `json:"fill"`
	}
	if err := json.Unmarshal(data, &wire); err != nil {
		return err
	}
	if wire.AudioTrack != nil && (wire.Kind != "file" || string(wire.AudioTrack) == "null" ||
		json.Unmarshal(wire.AudioTrack, &wire.plain.AudioTrack) != nil || wire.plain.AudioTrack < 0 || wire.plain.AudioTrack > 64) {
		return errors.New("audio_track requires a file and an integer from 0 to 64")
	}
	if wire.Fill != nil {
		if wire.Kind != "desktop" || (string(wire.Fill) != "true" && string(wire.Fill) != "false") {
			return errors.New("fill requires a desktop source and a boolean")
		}
		wire.plain.Fill = string(wire.Fill) == "true"
	}
	*s = sourceSpec(wire.plain)
	return nil
}


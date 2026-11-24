package recorder

import "strings"

const stderrTailLimit = 4 << 10

type tailBuffer struct {
	data      []byte
	truncated bool
}

func (b *tailBuffer) Write(chunk []byte) (int, error) {
	b.data = append(b.data, chunk...)
	if overflow := len(b.data) - stderrTailLimit; overflow > 0 {
		b.data = append(b.data[:0], b.data[overflow:]...)
		b.truncated = true
	}
	return len(chunk), nil
}

func (b *tailBuffer) String() string {
	text := string(b.data)
	if !b.truncated {
		return text
	}
	if _, rest, found := strings.Cut(text, "\n"); found {
		return rest
	}
	return text
}

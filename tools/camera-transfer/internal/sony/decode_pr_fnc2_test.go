package sony

import (
	"bytes"
	"encoding/binary"
	"testing"
)

func TestDecodeContentsZeroFilesAdvancesCursorWithoutDummyAsset(t *testing.T) {
	var buf bytes.Buffer
	buf.Write(make([]byte, 144))
	_ = binary.Write(&buf, binary.LittleEndian, uint32(1))
	_ = binary.Write(&buf, binary.LittleEndian, uint32(1))
	_ = binary.Write(&buf, binary.LittleEndian, uint32(99))
	buf.Write(make([]byte, 20))
	const expectedCursor = uint64(1767268800123)
	_ = binary.Write(&buf, binary.LittleEndian, expectedCursor)
	buf.Write(make([]byte, 24+12))
	_ = binary.Write(&buf, binary.LittleEndian, uint32(0))
	_ = binary.Write(&buf, binary.LittleEndian, uint32(0))

	page, err := decodeContents(buf.Bytes(), 1)
	if err != nil {
		t.Fatalf("decodeContents failed: %v", err)
	}
	if len(page.assets) != 0 {
		t.Fatalf("expected 0 dummy assets when files==0, got %+v", page.assets)
	}
	if page.itemCount != 1 {
		t.Fatalf("expected itemCount=1, got %d", page.itemCount)
	}
	if !page.hasNextCursor || page.nextCursor != expectedCursor {
		t.Fatalf("expected nextCursor=%d, got has=%v val=%d", expectedCursor, page.hasNextCursor, page.nextCursor)
	}
}

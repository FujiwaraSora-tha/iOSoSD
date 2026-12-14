// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"encoding/binary"
	"testing"
)

// A thin arm64 Mach-O with __TEXT,__text holding RETAB, BRAA X16, X17 and a plain NOP:
// the first two are rewritten, the NOP is not; a fat wrapper around it gives the same.
func testMachO() []byte {
	b := make([]byte, 0x4000)
	le := binary.LittleEndian
	le.PutUint32(b[0:], machMagic64)
	le.PutUint32(b[4:], cpuTypeArm64)
	le.PutUint32(b[16:], 1)     // ncmds
	le.PutUint32(b[20:], 72+80) // sizeofcmds
	lc := b[32:]
	le.PutUint32(lc[0:], lcSegment64)
	le.PutUint32(lc[4:], 72+80)
	copy(lc[8:], "__TEXT")
	le.PutUint64(lc[24:], 0x100000000) // vmaddr
	le.PutUint64(lc[32:], 0x4000)      // vmsize
	le.PutUint64(lc[40:], 0)           // fileoff
	le.PutUint64(lc[48:], 0x4000)      // filesize
	le.PutUint32(lc[64:], 1)           // nsects
	s := lc[72:]
	copy(s[0:], "__text")
	copy(s[16:], "__TEXT")
	le.PutUint64(s[32:], 0x100001000) // addr
	le.PutUint64(s[40:], 12)          // size
	le.PutUint32(s[48:], 0x1000)      // offset
	le.PutUint32(s[64:], sectInstrPure|sectInstrSome)
	le.PutUint32(b[0x1000:], insnRetab)
	le.PutUint32(b[0x1004:], 0xD71F0A11) // braa x16, x17
	le.PutUint32(b[0x1008:], insnNop)
	return b
}

func TestRewriteMachOThinAndFat(t *testing.T) {
	o := Options{NoPauth: true}
	b := testMachO()
	if n := rewriteMachO(b, o); n != 2 {
		t.Fatalf("thin: rewritten %d, want 2", n)
	}
	le := binary.LittleEndian
	if le.Uint32(b[0x1000:]) != insnRet || le.Uint32(b[0x1004:]) != 0xD61F0200 || le.Uint32(b[0x1008:]) != insnNop {
		t.Fatalf("thin: %08x %08x %08x", le.Uint32(b[0x1000:]), le.Uint32(b[0x1004:]), le.Uint32(b[0x1008:]))
	}
	fat := make([]byte, 0x4000+0x4000)
	binary.BigEndian.PutUint32(fat[0:], fatMagic)
	binary.BigEndian.PutUint32(fat[4:], 1)
	binary.BigEndian.PutUint32(fat[8+8:], 0x4000)  // offset
	binary.BigEndian.PutUint32(fat[8+12:], 0x4000) // size
	copy(fat[0x4000:], testMachO())
	if n := rewriteMachO(fat, o); n != 2 {
		t.Fatalf("fat: rewritten %d, want 2", n)
	}
	if rewriteMachO(fat, o) != 0 {
		t.Fatal("a second pass rewrites again")
	}
}

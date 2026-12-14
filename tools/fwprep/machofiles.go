// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"encoding/binary"
	"io/fs"
	"os"
	"path/filepath"
	"strings"
)

// The firmware's executables and libraries outside the shared cache (apps, daemons,
// plug-ins such as audiomxd's VirtualAudio) get the cache's one-for-one rewrites too
// (rewriteCode): on a device without PAuth each of their PAC instructions would otherwise
// trap. ikernel verifies no code signature (kernel/codesign.cpp), and the code directory
// itself is left as it is, so the cdhash csops reports does not change.

const (
	fatMagic   = 0xCAFEBABE // big-endian
	fatMagic64 = 0xCAFEBABF
)

// rewriteMachO rewrites the arm64 slices of a Mach-O (thin or fat) in b. Returns the
// number of instructions rewritten.
func rewriteMachO(b []byte, o Options) int {
	if len(b) < 8 {
		return 0
	}
	switch binary.BigEndian.Uint32(b) {
	case fatMagic, fatMagic64:
		wide := binary.BigEndian.Uint32(b) == fatMagic64
		n := int(binary.BigEndian.Uint32(b[4:]))
		entry := 20
		if wide {
			entry = 32
		}
		total := 0
		for i := 0; i < n && 8+(i+1)*entry <= len(b); i++ {
			e := b[8+i*entry:]
			var off, size uint64
			if wide {
				off, size = binary.BigEndian.Uint64(e[8:]), binary.BigEndian.Uint64(e[16:])
			} else {
				off, size = uint64(binary.BigEndian.Uint32(e[8:])), uint64(binary.BigEndian.Uint32(e[12:]))
			}
			if off+size <= uint64(len(b)) {
				total += rewriteThin(b[:off+size], off, o)
			}
		}
		return total
	}
	return rewriteThin(b, 0, o)
}

// rewriteThin rewrites the slice at off: its __TEXT, as one mapping from the segment's
// address, which rewriteCode walks as it walks an image in the cache.
func rewriteThin(b []byte, off uint64, o Options) int {
	if off+32 > uint64(len(b)) || le.Uint32(b[off:]) != machMagic64 || le.Uint32(b[off+4:]) != cpuTypeArm64 {
		return 0
	}
	ncmds, cmdsEnd := le.Uint32(b[off+16:]), off+32+uint64(le.Uint32(b[off+20:]))
	if cmdsEnd > uint64(len(b)) {
		return 0
	}
	for i, lc := uint32(0), off+32; i < ncmds && lc+8 <= cmdsEnd; i++ {
		cmd, size := le.Uint32(b[lc:]), uint64(le.Uint32(b[lc+4:]))
		if size < 8 || lc+size > cmdsEnd {
			break
		}
		if cmd == lcSegment64 && size >= 72 && strings.TrimRight(string(b[lc+8:lc+24]), "\x00") == "__TEXT" {
			vmaddr, fileoff, filesize := le.Uint64(b[lc+24:]), le.Uint64(b[lc+40:]), le.Uint64(b[lc+48:])
			if fileoff != 0 || off+filesize > uint64(len(b)) {
				return 0
			}
			return rewriteCode(b, mapping{addr: vmaddr, size: filesize, foff: off}, o)
		}
		lc += size
	}
	return 0
}

// rewriteFiles rewrites every Mach-O under root but the shared cache's files. Returns the
// files changed and the instructions rewritten.
func rewriteFiles(root string, o Options, dry bool, backup string) (int, int, error) {
	files, total := 0, 0
	err := filepath.WalkDir(root, func(p string, d fs.DirEntry, err error) error {
		if err != nil || !d.Type().IsRegular() || strings.HasPrefix(d.Name(), "dyld_shared_cache") {
			return nil
		}
		f, err := os.Open(p)
		if err != nil {
			return nil
		}
		var head [4]byte
		_, rerr := f.ReadAt(head[:], 0)
		f.Close()
		if rerr != nil {
			return nil
		}
		m := binary.LittleEndian.Uint32(head[:])
		if m != machMagic64 && binary.BigEndian.Uint32(head[:]) != fatMagic && binary.BigEndian.Uint32(head[:]) != fatMagic64 {
			return nil
		}
		n := 0
		if dry || backup != "" { // counted on a copy first
			b, err := os.ReadFile(p)
			if err != nil {
				return nil
			}
			orig := append([]byte(nil), b...)
			if n = rewriteMachO(b, o); n == 0 || dry {
				if n > 0 {
					files++
					total += n
				}
				return nil
			}
			rel, _ := filepath.Rel(root, p)
			dst := filepath.Join(backup, rel)
			if _, err := os.Stat(dst); os.IsNotExist(err) { // a second run keeps the first's original
				if os.MkdirAll(filepath.Dir(dst), 0o700) != nil || os.WriteFile(dst, orig, 0o600) != nil {
					return nil // not kept: not changed either
				}
			}
			n = 0
		}
		if err := mapFile(p, func(b []byte) error { n = rewriteMachO(b, o); return nil }); err != nil {
			return nil // a file that cannot be written stays as it is: it traps
		}
		if n > 0 {
			files++
			total += n
		}
		return nil
	})
	return files, total, err
}

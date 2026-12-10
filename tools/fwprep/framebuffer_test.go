// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"bytes"
	"os"
	"path/filepath"
	"testing"

	"github.com/blacktop/go-plist"
)

func TestEnsureFramebufferPreference(t *testing.T) {
	for _, tc := range []struct {
		name      string
		before    []byte
		keep      bool
		wantError bool
	}{
		{name: "new"},
		{name: "XML", before: []byte(`<plist version="1.0"><dict><key>Other</key><string>keep</string></dict></plist>`)},
		{name: "binary"},
		{name: "override", before: []byte(`<plist version="1.0"><dict><key>CAEnableDeepFramebuffer</key><true/></dict></plist>`), keep: true},
		{name: "malformed", before: []byte("bplist00not a plist"), keep: true, wantError: true},
	} {
		t.Run(tc.name, func(t *testing.T) {
			root := t.TempDir()
			path := filepath.Join(root, "private/var/Managed Preferences/mobile/.GlobalPreferences.plist")
			if tc.name == "binary" {
				var err error
				tc.before, err = plist.Marshal(map[string]any{"Other": "keep"}, plist.BinaryFormat)
				if err != nil {
					t.Fatal(err)
				}
			}
			if tc.before != nil {
				if err := os.MkdirAll(filepath.Dir(path), 0o755); err != nil {
					t.Fatal(err)
				}
				if err := os.WriteFile(path, tc.before, 0o640); err != nil {
					t.Fatal(err)
				}
			}
			if err := ensureFramebufferPreference(root); (err != nil) != tc.wantError {
				t.Fatalf("ensure: %v", err)
			}
			got, err := os.ReadFile(path)
			if err != nil {
				t.Fatal(err)
			}
			if tc.keep {
				if !bytes.Equal(got, tc.before) {
					t.Fatal("existing preference file was changed")
				}
				return
			}
			var prefs map[string]any
			if _, err := plist.Unmarshal(got, &prefs); err != nil {
				t.Fatal(err)
			}
			if prefs["CAEnableDeepFramebuffer"] != false {
				t.Fatalf("missing 8-bit setting: %v", prefs)
			}
			if tc.before != nil {
				if prefs["Other"] != "keep" {
					t.Fatalf("other preferences were lost: %v", prefs)
				}
				if info, err := os.Stat(path); err != nil || info.Mode().Perm() != 0o640 {
					t.Fatalf("original mode not preserved: %v, %v", info, err)
				}
			}
			if err := ensureFramebufferPreference(root); err != nil {
				t.Fatal(err)
			}
			if again, err := os.ReadFile(path); err != nil || !bytes.Equal(got, again) {
				t.Fatalf("second migration changed file: %v", err)
			}
		})
	}
}

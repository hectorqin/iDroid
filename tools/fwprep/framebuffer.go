// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"flag"
	"fmt"
	"os"
	"path/filepath"

	"github.com/blacktop/go-plist"
)

// Core Animation's 10-bit framebuffer uses attachment feedback loops that not
// all drivers support. Prefer BGRA without replacing other managed preferences.
func ensureFramebufferPreference(root string) error {
	const key = "CAEnableDeepFramebuffer"
	dir := filepath.Join(root, "private/var/Managed Preferences/mobile")
	path := filepath.Join(dir, ".GlobalPreferences.plist")
	prefs := make(map[string]any)
	format, mode := plist.BinaryFormat, os.FileMode(0o644)
	info, err := os.Lstat(path)
	if err == nil {
		if !info.Mode().IsRegular() {
			return fmt.Errorf("%s is not a regular file", path)
		}
		raw, err := os.ReadFile(path)
		if err != nil {
			return err
		}
		got, err := plist.Unmarshal(raw, &prefs)
		if err != nil {
			return fmt.Errorf("read %s: %w", path, err)
		}
		if _, ok := prefs[key]; ok {
			return nil
		}
		format, mode = got, info.Mode().Perm()
	} else if !os.IsNotExist(err) {
		return err
	} else if err := os.MkdirAll(dir, 0o755); err != nil {
		return err
	}

	prefs[key] = false
	data, err := plist.Marshal(prefs, format)
	if err != nil {
		return err
	}
	f, err := os.CreateTemp(dir, ".GlobalPreferences.plist.*")
	if err != nil {
		return err
	}
	defer os.Remove(f.Name())
	if _, err = f.Write(data); err == nil {
		err = f.Chmod(mode)
	}
	closeErr := f.Close()
	if err != nil {
		return err
	}
	if closeErr != nil {
		return closeErr
	}
	return os.Rename(f.Name(), path)
}

func framebufferCmd(args []string) error {
	fl := flag.NewFlagSet("framebuffer", flag.ExitOnError)
	root := fl.String("root", "", "the root ikernel boots")
	fl.Parse(args)
	if *root == "" || fl.NArg() != 0 {
		usage()
	}
	return ensureFramebufferPreference(*root)
}

// SPDX-License-Identifier: GPL-3.0-or-later

package dev.idroid.panel;

import android.content.Context;
import android.util.Log;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.Arrays;
import java.util.Enumeration;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;

/**
 * This project's own files for iOS's side that the package carries as assets and puts into
 * the root at every boot, so that they are always of the package's build: the speaker's
 * driver (guest/audio, scripts/build-audio.sh), which scripts/install-audio.sh puts there
 * from a computer, and the installer and DNS daemons with their launchd jobs.
 * The app also installs the managed preference for an 8-bit framebuffer and remakes an
 * older IOKit registry.
 */
final class GuestFiles {
    private static final String TAG = "iDroid";

    private GuestFiles() { }

    static void install(Context c, File root) {
        copy(c, "assets/audio/iDroidAudio.driver/", new File(root, "Library/Audio/Plug-Ins/HAL/iDroidAudio.driver"));
        if (copy(c, "assets/daemons/", new File(root, "usr/libexec")) > 0) daemonJobs(c, root);
        // Use the same plist merge as a firmware install, preserving unrelated preferences.
        // fwprep is the only writer: it keeps an existing dictionary and adds the key when
        // it is absent. A failure is logged rather than replaced with a new plist.
        fwprep(c, root, "framebuffer");
        registry(c, root);
    }

    /**
     * The IOKit registry of this build's fwprep: `fwprep registry -root` makes it again when an
     * older one made it, from the device tree the root keeps, or, in a root installed before
     * it kept one, from the download's or by updating the existing registry in place.
     */
    private static void registry(Context c, File root) {
        File fwprep = new File(c.getApplicationInfo().nativeLibraryDir, "libfwprep.so");
        if (!fwprep.exists()) return;
        File tree = new File(FirmwareDownload.dir(c), "DeviceTree.d27ap.im4p");
        java.util.List<String> cmd = new java.util.ArrayList<>(
                Arrays.asList(fwprep.getPath(), "registry", "-root", root.getPath()));
        if (tree.exists()) cmd.add(tree.getPath());
        Process p = null;
        try {
            if (Thread.currentThread().isInterrupted()) return;
            p = new ProcessBuilder(cmd)
                    .redirectErrorStream(true)
                    .redirectOutput(new File(root.getParentFile(), "fwprep-registry.log"))
                    .start();
            if (!p.waitFor(30, java.util.concurrent.TimeUnit.SECONDS))
                Log.w(TAG, "fwprep registry timed out (files/fwprep-registry.log)");
            else if (p.exitValue() != 0) Log.w(TAG, "fwprep registry failed (files/fwprep-registry.log)");
        } catch (IOException e) {
            Log.w(TAG, "cannot make the registry again", e);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        } finally {
            if (p != null && p.isAlive()) p.destroyForcibly();
        }
    }

    // fwprep owns the job cache, which a firmware install replaces.
    private static void daemonJobs(Context c, File root) {
        File cache = new File(root, "System/Library/xpc/launchd.plist");
        try {
            // A binary plist keeps its strings as they are: the label is in it once the job is.
            byte[] all = readAll(cache);
            String jobs = new String(all, java.nio.charset.StandardCharsets.ISO_8859_1);
            if (jobs.contains("dev.idroid.installd") &&
                    jobs.contains("dev.idroid.dns") == new File(root, "usr/libexec/idroid-dns").exists()) return;
        } catch (IOException e) {
            Log.w(TAG, "cannot inspect the launchd cache", e);
        }
        fwprep(c, root, "job");
    }

    private static void fwprep(Context c, File root, String command) {
        if (Thread.currentThread().isInterrupted()) return;
        File executable = new File(c.getApplicationInfo().nativeLibraryDir, "libfwprep.so");
        if (!executable.isFile()) {
            Log.w(TAG, "no fwprep in this build: cannot run " + command);
            return;
        }
        String log = "fwprep-" + command + ".log";
        Process p = null;
        try {
            p = new ProcessBuilder(executable.getPath(), command, "-root", root.getPath())
                    .redirectErrorStream(true)
                    .redirectOutput(new File(root.getParentFile(), log))
                    .start();
            if (!p.waitFor(30, java.util.concurrent.TimeUnit.SECONDS))
                Log.w(TAG, "fwprep " + command + " timed out (files/" + log + ")");
            else if (p.exitValue() != 0)
                Log.w(TAG, "fwprep " + command + " failed (files/" + log + ")");
        } catch (IOException e) {
            Log.w(TAG, "cannot run fwprep " + command, e);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        } finally {
            if (p != null && p.isAlive()) p.destroyForcibly();
        }
    }

    /**
     * The package's files under `prefix` into `to`, where they differ; none: nothing.
     * Returns how many files the package has there (0 also when it cannot be read).
     */
    private static int copy(Context c, String prefix, File to) {
        int files = 0;
        try (ZipFile apk = new ZipFile(c.getApplicationInfo().sourceDir)) {
            for (Enumeration<? extends ZipEntry> all = apk.entries(); all.hasMoreElements(); ) {
                ZipEntry e = all.nextElement();
                if (e.isDirectory() || !e.getName().startsWith(prefix)) continue;
                files++;
                File f = new File(to, e.getName().substring(prefix.length()));
                if (!f.getCanonicalPath().startsWith(to.getCanonicalPath() + File.separator)) continue;
                f.getParentFile().mkdirs();
                byte[] bytes;
                try (InputStream in = apk.getInputStream(e)) {
                    bytes = readAll(in);
                }
                if (f.exists() && f.length() == bytes.length && Arrays.equals(bytes, readAll(f))) continue;
                // A new file, not the old one written over: a process that has it mapped keeps its own.
                File fresh = new File(f.getPath() + ".new");
                try (OutputStream out = new FileOutputStream(fresh)) {
                    out.write(bytes);
                }
                if (!fresh.renameTo(f)) throw new IOException("cannot put " + f + " in place");
                f.setExecutable(true, false);
            }
        } catch (IOException e) {
            Log.w(TAG, "cannot install " + prefix, e);
            return 0;
        }
        return files;
    }

    private static byte[] readAll(InputStream in) throws IOException {
        ByteArrayOutputStream all = new ByteArrayOutputStream();
        byte[] buf = new byte[65536];
        for (int n; (n = in.read(buf)) > 0; ) all.write(buf, 0, n);
        return all.toByteArray();
    }

    private static byte[] readAll(File f) throws IOException {
        try (InputStream in = new FileInputStream(f)) {
            return readAll(in);
        }
    }
}

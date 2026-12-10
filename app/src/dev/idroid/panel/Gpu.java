package dev.idroid.panel;

import android.content.Context;
import android.hardware.display.DisplayManager;
import android.util.Log;
import android.view.Display;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.io.RandomAccessFile;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Enumeration;
import java.util.List;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;

/**
 * Hardware rendering (gpu/README.md): the GPU's host, a process of this app beside iOS's.
 * The package carries it as three native libraries, the one place an app may execute a
 * file from: libgpuhost.so (gpu-host), libreims_vgpu.so (the library it holds the device
 * of) and libreims_vgpu_compile.so (the library's shader compile helper). iOS's side, the
 * Metal bundle, is among the package's assets and goes into the root at every boot, so
 * the two ends are always of one build.
 */
final class Gpu {
    private static final String TAG = "iDroid";
    /** The host's socket, in the abstract namespace: this app's processes alone may connect. */
    private static final String SOCKET = "@dev.idroid.panel.gpu";
    private static final String BUNDLE = "assets/gpu/reims-graphics.bundle/";
    static final String[] PROGRAMS = {"libgpuhost.so", "libreims_vgpu_compile.so", "libidroidrelay.so"};

    private Gpu() { }

    /**
     * Starts the host and returns ikernel's options for a boot that draws with it; none
     * where there is no host to start (a package built without it, a file `no-gpu` beside
     * the root, a GPU the library does not take): iOS then draws on the CPU.
     */
    static List<String> start(Context c, File home) {
        String libs = c.getApplicationInfo().nativeLibraryDir;
        File host = new File(libs, "libgpuhost.so");
        if (!host.exists() || new File(home, "no-gpu").exists()) return Collections.emptyList();
        File dir = new File(home, "gpu"), log = new File(home, "gpu-host.log");
        new File(dir, "tmp").mkdirs();
        try {
            installBundle(c, new File(home, "root/System/Library/Extensions/reims-graphics.bundle"));
            if (launch(c, host, dir, log, false)) return options(c);
            Log.w(TAG, "the GPU's host did not start (files/gpu-host.log): drawing on the CPU");
        } catch (IOException e) {
            Log.w(TAG, "no GPU's host: drawing on the CPU", e);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
        return Collections.emptyList();
    }

    enum Probe { YES, NO_HOST, REFUSED }

    /**
     * Can this device's GPU draw for iOS? The host is started as a boot starts it (without
     * the display, on a socket of its own) and asked nothing: it listens once the library
     * has taken the device. A few seconds; not on the main thread.
     */
    static Probe probe(Context c) {
        File host = new File(c.getApplicationInfo().nativeLibraryDir, "libgpuhost.so");
        if (!host.exists()) return Probe.NO_HOST;
        File dir = new File(Kernel.home(c), "gpu"), log = new File(Kernel.home(c), "gpu-probe.log");
        new File(dir, "tmp").mkdirs();
        try {
            return launch(c, host, dir, log, true) ? Probe.YES : Probe.REFUSED;
        } catch (IOException e) {
            Log.w(TAG, "the GPU's host did not start", e);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
        return Probe.REFUSED;
    }

    /** Probe and boot try the same drivers, with independent sockets. */
    private static boolean launch(Context c, File host, File dir, File log, boolean probe)
            throws IOException, InterruptedException {
        if (Turnip.supported(c)) {
            try {
                File driver = Turnip.prepare(c);
                if (tryHost(c, host, dir, log, probe, driver)) return true;
            } catch (IOException e) {
                Log.w(TAG, "cannot prepare packaged Turnip", e);
            }
            Log.w(TAG, "packaged Turnip did not start; trying system Vulkan");
        }
        return tryHost(c, host, dir, log, probe, null);
    }

    private static boolean tryHost(Context c, File host, File dir, File log, boolean probe, File driver)
            throws IOException, InterruptedException {
        List<String> cmd = new ArrayList<>();
        cmd.add(host.getPath());
        List<String> flags = probe ? Collections.emptyList() : Kernel.lines(new File(Kernel.home(c), "gpu-host.args"));
        if (flags.isEmpty()) cmd.add("-v"); else cmd.addAll(flags);
        // Turnip draws the IOSurface; ikernel sends its pixels over the panel link. This ICD
        // has no Android window extension. System Vulkan keeps the native display relay.
        if (!probe && driver == null)
            Collections.addAll(cmd, "--display", new File(host.getParentFile(), "libidroidrelay.so").getPath());
        cmd.add(probe ? SOCKET + "-probe" : SOCKET);
        ProcessBuilder b = new ProcessBuilder(cmd).directory(dir).redirectErrorStream(true).redirectOutput(log);
        b.environment().put("HOME", dir.getPath());
        b.environment().put("TMPDIR", new File(dir, "tmp").getPath());
        if (driver != null) {
            b.environment().put("LD_LIBRARY_PATH", driver.getPath() + ":" + host.getParent());
            b.environment().put("VK_DRIVER_FILES", new File(driver, "freedreno.json").getPath());
        }
        Process p = b.start();
        boolean keep = false;
        try {
            for (int i = 0; i < 150 && p.isAlive(); i++) {
                if (says(log, "listening on")) {
                    keep = !probe;
                    Log.i(TAG, (probe ? "GPU probe: " : "GPU host: ") + (driver != null ? "packaged Turnip" : "system Vulkan"));
                    return true;
                }
                Thread.sleep(100);
            }
            return false;
        } finally {
            if (!keep && p.isAlive()) {
                p.destroyForcibly();
                p.waitFor();  // release the socket before the next driver is tried
            }
        }
    }

    /** What scripts/boot-gpu.sh gives ikernel, and why, is said there. */
    private static List<String> options(Context c) {
        List<String> o = new ArrayList<>();
        Collections.addAll(o, "--gpu", SOCKET, "--gpu-not", "cameracaptured",
                "--guest-env", "CA_DISABLE_PRECOMPILED_PIPELINES=1",
                "--guest-env", "CA_DISABLE_COMPRESSED_CG_IMAGES=1",
                "--guest-env", "RB_DISABLE_GPU=1",
                "--guest-env", "CA_DISABLE_COMPUTE_BLUR=1");
        // iOS draws as often as this screen refreshes at its fastest.
        float fastest = 0;
        Display d = c.getSystemService(DisplayManager.class).getDisplay(Display.DEFAULT_DISPLAY);
        if (d != null) for (Display.Mode m : d.getSupportedModes()) fastest = Math.max(fastest, m.getRefreshRate());
        if (Math.round(fastest) > 60) Collections.addAll(o, "--refresh", String.valueOf(Math.round(fastest)));
        return o;
    }

    /** The bundle's files out of the package into `to`, where they differ. */
    private static void installBundle(Context c, File to) throws IOException {
        try (ZipFile apk = new ZipFile(c.getApplicationInfo().sourceDir)) {
            for (Enumeration<? extends ZipEntry> all = apk.entries(); all.hasMoreElements(); ) {
                ZipEntry e = all.nextElement();
                if (e.isDirectory() || !e.getName().startsWith(BUNDLE)) continue;
                File f = new File(to, e.getName().substring(BUNDLE.length()));
                if (!f.getCanonicalPath().startsWith(to.getCanonicalPath() + File.separator)) continue;
                f.getParentFile().mkdirs();
                try (InputStream in = apk.getInputStream(e)) {
                    byte[] bytes = readAll(in);
                    if (f.exists() && f.length() == bytes.length && java.util.Arrays.equals(bytes, readAll(f))) continue;
                    // A new file, not the old one written over: a process that has it mapped keeps its own.
                    File fresh = new File(f.getPath() + ".new");
                    try (OutputStream out = new FileOutputStream(fresh)) {
                        out.write(bytes);
                    }
                    if (!fresh.renameTo(f)) throw new IOException("cannot put " + f + " in place");
                }
            }
        }
    }

    private static byte[] readAll(InputStream in) throws IOException {
        java.io.ByteArrayOutputStream all = new java.io.ByteArrayOutputStream();
        byte[] buf = new byte[65536];
        for (int n; (n = in.read(buf)) > 0; ) all.write(buf, 0, n);
        return all.toByteArray();
    }

    private static byte[] readAll(File f) throws IOException {
        try (InputStream in = new java.io.FileInputStream(f)) {
            return readAll(in);
        }
    }

    private static boolean says(File log, String what) {
        try (RandomAccessFile r = new RandomAccessFile(log, "r")) {
            byte[] b = new byte[(int) Math.min(r.length(), 65536)];
            r.readFully(b);
            return new String(b, java.nio.charset.StandardCharsets.ISO_8859_1).contains(what);
        } catch (IOException e) {
            return false;
        }
    }
}

package dev.idroid.panel;

import android.content.Context;
import android.os.Build;
import org.json.JSONObject;

import java.io.BufferedReader;
import java.io.File;
import java.io.IOException;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;

/** Only the SM8550 build uses this headless Vulkan ICD. Its code lives in the signed APK's
 * native library directory. Only name aliases and the ICD manifest live in the cache. */
final class Turnip {
    private Turnip() { }

    static boolean supported(Context c) {
        return Build.VERSION.SDK_INT >= 31 && ("SM8550".equalsIgnoreCase(Build.SOC_MODEL)
                || Build.SOC_MODEL.regionMatches(true, 0, "SM8550-", 0, 7))
                && new File(c.getApplicationInfo().nativeLibraryDir, "libidroid_tu_libvulkan_so_1.so").isFile();
    }

    static synchronized File prepare(Context c) throws IOException {
        Path dir = new File(c.getCodeCacheDir(), "turnip").toPath();
        Files.createDirectories(dir);
        Path libs = new File(c.getApplicationInfo().nativeLibraryDir).toPath();
        try (BufferedReader reader = new BufferedReader(new InputStreamReader(
                c.getAssets().open("gpu/turnip/libraries.txt"), StandardCharsets.UTF_8))) {
            for (String line; (line = reader.readLine()) != null;) {
                String[] pair = line.split(" ");
                if (pair.length != 2 || !pair[0].matches("lib[A-Za-z0-9_+.\\-]+")
                        || !pair[1].matches("libidroid_tu_[A-Za-z0-9_+\\-]+\\.so"))
                    throw new IOException("invalid packaged GPU library name");
                Path target = libs.resolve(pair[1]), link = dir.resolve(pair[0]);
                if (!Files.isRegularFile(target)) throw new IOException("missing " + pair[1]);
                if (Files.isSymbolicLink(link) && Files.readSymbolicLink(link).equals(target)) continue;
                Path fresh = dir.resolve(pair[0] + ".new");
                Files.deleteIfExists(fresh);
                Files.createSymbolicLink(fresh, target);
                Files.move(fresh, link, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
            }
        }
        Path icd = dir.resolve("libvulkan_freedreno.so");
        if (!Files.isSymbolicLink(icd) || !Files.exists(dir.resolve("libvulkan.so.1")))
            throw new IOException("incomplete packaged Vulkan driver");
        String manifest = "{\"file_format_version\":\"1.0.0\",\"ICD\":{\"api_version\":\"1.4.363\",\"library_path\":"
                + JSONObject.quote(Files.readSymbolicLink(icd).toString()) + "}}";
        Path fresh = dir.resolve("freedreno.json.new");
        Files.write(fresh, manifest.getBytes(StandardCharsets.UTF_8));
        Files.move(fresh, dir.resolve("freedreno.json"), StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
        return dir.toFile();
    }
}

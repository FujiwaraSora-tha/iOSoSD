// SPDX-License-Identifier: GPL-3.0-or-later
package dev.idroid.panel;

import android.content.Context;
import android.os.Handler;
import android.os.Looper;
import android.widget.Toast;

import java.io.File;

/**
 * iOSoSD (sd680): ikernel learns the shared cache's busiest emulated instructions as iOS runs
 * (kernel/isa_compat.cpp, learn) and appends them to .idroid-sites beside the cache. The
 * loader sends them to trampolines only when the cache is first mapped, at an iOS boot
 * (kernel/loader.cpp, hot_sites): what is learned during a boot helps from the next one on.
 * This says so once a boot, when enough has been learned since it began.
 */
final class LearnedSites {
    private static final long CHECK_MS = 5 * 60 * 1000;
    private static final int ENOUGH = 64;  // new sites worth an iOS restart
    private static final Handler MAIN = new Handler(Looper.getMainLooper());
    private static int generation;

    private LearnedSites() {}

    static File file(File home) {
        return new File(home, "root/private/preboot/Cryptexes/OS/System/Library/Caches/com.apple.dyld/.idroid-sites");
    }

    /** The sites in the file, each once: a site the loop of a busy process reports again repeats. */
    static java.util.Set<String> sites(File f) {
        java.util.Set<String> all = new java.util.HashSet<>();
        try (java.io.BufferedReader in = new java.io.BufferedReader(new java.io.FileReader(f))) {
            for (String line; (line = in.readLine()) != null; ) if (!line.isEmpty()) all.add(line);
        } catch (java.io.IOException e) {
            // none learned yet
        }
        return all;
    }

    /** At a boot: watch for what this boot learns. */
    static void watch(Context c, File home) {
        final Context app = c.getApplicationContext();
        final File f = file(home);
        final java.util.Set<String> atBoot = sites(f);
        final int mine;
        synchronized (LearnedSites.class) {
            mine = ++generation;
        }
        MAIN.postDelayed(new Runnable() {
            @Override public void run() {
                synchronized (LearnedSites.class) {
                    if (mine != generation) return;  // a later boot watches now
                }
                if (!Kernel.started() || Kernel.ended()) return;
                java.util.Set<String> now = sites(f);
                now.removeAll(atBoot);
                int learned = now.size();
                if (learned >= ENOUGH) {
                    Toast.makeText(app, app.getString(R.string.learned_restart, learned), Toast.LENGTH_LONG).show();
                    return;
                }
                MAIN.postDelayed(this, CHECK_MS);
            }
        }, CHECK_MS);
    }
}

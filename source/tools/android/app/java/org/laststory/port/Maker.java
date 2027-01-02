package org.laststory.port;

import android.content.Context;
import java.io.*;
import java.nio.file.*;
import java.util.*;
import java.util.concurrent.*;
import java.util.concurrent.atomic.*;
import java.util.zip.*;

/**
 * Builds the game part (libgame.so) on this device, out of the player's own disc: the app itself holds nothing of the game.
 * The compiler and the linker lie with the app's libraries (Android runs programs from nowhere else); what they need is
 * unpacked from assets/kit.zip into the app's folder. Each finished piece stays: broken off, it goes on where it was.
 */
final class Maker {
    interface Said { void line(String s); }
    private final Context c;
    private final Said said;
    private final File kit, made, tmp;
    private final String programs;
    private final Set<Process> running = ConcurrentHashMap.newKeySet();
    int jobs;
    /** The player's choice, also while it builds: fewer pieces at a time, so that a phone without a fan stays cooler. It counts from the next piece on. */
    static volatile boolean gentle;
    private int atWork;
    private int most() { return gentle ? Math.min(jobs, 3) : jobs; }
    private synchronized void begin() throws InterruptedException { while (atWork >= most()) wait(500); ++atWork; }
    private synchronized void end() { --atWork; notifyAll(); }

    Maker(Context c, Said said) {
        this.c = c; this.said = said;
        kit = new File(c.getFilesDir(), "kit"); made = new File(c.getFilesDir(), "made"); tmp = new File(c.getCacheDir(), "make");
        programs = c.getApplicationInfo().nativeLibraryDir;
        android.app.ActivityManager.MemoryInfo m = new android.app.ActivityManager.MemoryInfo();
        c.getSystemService(android.app.ActivityManager.class).getMemoryInfo(m);
        jobs = Math.max(1, Math.min(Runtime.getRuntime().availableProcessors() - 1, (int) (m.availMem / (400L << 20))));      // a compiler takes up to 200 MB
    }

    /** Is this the app that builds the game part itself? */
    static boolean kit(Context c) { try (InputStream i = c.getAssets().open("kit-stamp.txt")) { return true; } catch (IOException e) { return false; } }
    /** The app with the game in it: the tools and the game part that a trial of the other app left in its place. */
    static void leftovers(Context c) throws IOException { clear(new File(c.getFilesDir(), "kit")); clear(new File(c.getFilesDir(), "made")); }
    static File result(Context c) { return new File(c.getFilesDir(), "made/libgame.so"); }

    /** The tools, once for each version of the app. */
    private void unpack() throws IOException, android.content.pm.PackageManager.NameNotFoundException {
        String is = c.getPackageManager().getPackageInfo(c.getPackageName(), 0).versionName;
        File mark = new File(kit, "version.txt");
        if (mark.exists() && new String(Files.readAllBytes(mark.toPath())).equals(is)) return;
        clear(kit);
        String root = kit.getCanonicalPath() + "/";
        byte[] b = new byte[1 << 16];
        try (ZipInputStream z = new ZipInputStream(new BufferedInputStream(c.getAssets().open(kit(c) ? "kit.zip" : "kit-undub.zip"), 1 << 16))) {
            for (ZipEntry e; (e = z.getNextEntry()) != null; ) {
                if (e.isDirectory()) continue;
                File f = new File(kit, e.getName());
                if (!f.getCanonicalPath().startsWith(root)) throw new IOException("a wrong name in kit.zip");
                f.getParentFile().mkdirs();
                try (OutputStream o = new FileOutputStream(f)) { for (int n; (n = z.read(b)) > 0; ) o.write(b, 0, n); }
            }
        }
        Files.write(mark.toPath(), is.getBytes());
    }

    static void clear(File f) throws IOException {
        if (!f.exists()) return;
        try (java.util.stream.Stream<Path> s = Files.walk(f.toPath())) { for (Path p : (Iterable<Path>) s.sorted(Comparator.reverseOrder())::iterator) Files.delete(p); }
    }

    private void run(String program, List<String> args) throws IOException, InterruptedException { run(program, args, null); }

    /** each: every line the program says; without it they are only kept for the error. */
    private void run(String program, List<String> args, Said each) throws IOException, InterruptedException { run(program, args, each, null); }
    /** from: gives the bytes that the program asks for (Packs). */
    private void run(String program, List<String> args, Said each, Packs.Source from) throws IOException, InterruptedException {
        List<String> all = new ArrayList<>(); all.add(programs + "/" + program); all.addAll(args);
        ProcessBuilder b = new ProcessBuilder(all).redirectErrorStream(true);
        if (args.contains("-")) b.redirectInput(ProcessBuilder.Redirect.INHERIT);                  // the disc copy (all)
        b.environment().put("LD_LIBRARY_PATH", kit + "/lib"); b.environment().put("TMPDIR", tmp.getPath()); b.environment().put("KIT", kit.getPath());
        Process p = b.start(); running.add(p);
        try {
            StringBuilder s = new StringBuilder();
            try (BufferedReader r = new BufferedReader(new InputStreamReader(p.getInputStream()))) { for (String l; (l = r.readLine()) != null; ) { if (from != null && l.startsWith("want ")) { from.give(l, p.getOutputStream()); continue; } if (each != null) each.line(l); s.append(l).append('\n'); if (s.length() > 1500) s.delete(0, s.length() - 1500); } }
            int code = p.waitFor();
            if (code != 0) throw new IOException(program + " ended with " + code + ": " + s);
        } finally { running.remove(p); p.destroy(); }
    }

    /** Is the game part there, and made by the same translator, headers and settings as this app's? Then an update needs no work. */
    static boolean current(Context c) {
        try (InputStream i = c.getAssets().open("kit-stamp.txt")) {
            File had = new File(c.getFilesDir(), "made/stamp.txt");
            return result(c).exists() && had.exists() && new String(Files.readAllBytes(had.toPath())).equals(new String(i.readAllBytes()));
        } catch (IOException e) { return false; }
    }

    /** The whole way: the player's disc copy -> the game's files in `game`, and the game part. Each step that is done is not done again.
     *  copy null: the game's files are all there (an update, or broken off later): no disc copy is needed any more. */
    void all(android.os.ParcelFileDescriptor copy, File game) throws Exception {
        long t = System.nanoTime();
        if (copy != null) android.system.Os.dup2(copy.getFileDescriptor(), 0);              // our own stdin, which the programs take over: they need no path to it, and no right of their own
        final String image = "-";
        said.line("making: the tools");
        unpack(); tmp.mkdirs(); made.mkdirs();
        if (copy != null) run("libkit_python.so", Arrays.asList("phone", "check", image));
        double tools = seconds(t);
        final int at = Math.max(1, Math.min(gentle ? 2 : 4, jobs)); final long[] have = new long[at], of = new long[at];
        if (copy != null) together(at, k -> () -> {
            run("libkit_python.so", Arrays.asList("phone", "unpack", image, game.getPath(), "" + k, "" + at), l -> {
                String[] w = l.split(" ");
                if (w.length != 4 || !w[0].equals("unpacked")) return;
                long n = 0, m = 0;
                synchronized (have) { have[k] = Long.parseLong(w[2]); of[k] = Long.parseLong(w[3]); for (int i = 0; i < at; i++) { n += have[i]; m += of[i]; } }
                said.line("unpacking: " + (n >> 20) + " MB of " + (m >> 20) + " after " + Math.round(seconds(t)) + " s");
            });
            return null;
        });
        double unpacked = seconds(t);
        File src = new File(made, "src"), done = new File(made, "src.txt");
        byte[] stamp;                                                          // sources of another version of the app: nothing of them may stay
        try (InputStream i = c.getAssets().open("kit-stamp.txt")) { stamp = i.readAllBytes(); }
        if (!done.exists() || !Arrays.equals(Files.readAllBytes(done.toPath()), stamp)) {
            said.line("translating: after " + Math.round(unpacked) + " s");
            Files.deleteIfExists(done.toPath()); clear(src); src.mkdirs(); clear(new File(made, "obj"));              // (other sources: no old piece may stay)
            run("libkit_python.so", Arrays.asList("phone", "translate", game.getPath(), src.getPath()));
            Files.copy(new File(kit, "port/part.cpp").toPath(), new File(src, "part.cpp").toPath(), StandardCopyOption.REPLACE_EXISTING);
            Files.write(done.toPath(), stamp);
        }
        double translated = seconds(t);
        compile(src);
        Files.write(new File(made, "stamp.txt").toPath(), stamp);
        Files.copy(new File(src, "symbols.tsv").toPath(), new File(game.getParentFile().equals(Card.place(c)) ? Setup.home(c) : game.getParentFile(), "symbols.tsv").toPath(), StandardCopyOption.REPLACE_EXISTING);      // the names of the functions, for the log
        clear(src); done.delete();
        said.line(String.format(Locale.ROOT, "made: %.0f s in all: tools %.0f, unpacking %.0f, translating %.0f, compiling %.0f; %d MB", seconds(t), tools, unpacked - tools, translated - unpacked, seconds(t) - translated, result(c).length() >> 20));
    }

    /** phone/packs.py on the player's folder: look, undub or hdtex; the other app's small kit does for it too. */
    void packs(Packs.Source from, String what, String... more) throws Exception {
        unpack(); tmp.mkdirs();
        StringBuilder l = new StringBuilder();
        for (int i = 0; i < from.names.size(); ++i) l.append(from.sizes.get(i)).append('\t').append(from.names.get(i)).append('\n');
        File list = new File(tmp, "packs.txt");
        Files.write(list.toPath(), l.toString().getBytes(java.nio.charset.StandardCharsets.UTF_8));
        List<String> a = new ArrayList<>(Arrays.asList("phone", what, "@" + list));
        a.addAll(Arrays.asList(more));
        run("libkit_python.so", a, said, from);
    }

    private interface Piece { Callable<Void> of(int k); }
    /** All of them at once; the first that fails ends the others. */
    private void together(int n, Piece piece) throws Exception {
        ExecutorService pool = Executors.newFixedThreadPool(n);
        CompletionService<Void> each = new ExecutorCompletionService<>(pool);
        try {
            for (int k = 0; k < n; k++) each.submit(piece.of(k));
            for (int k = 0; k < n; k++) each.take().get();
        } catch (ExecutionException e) { throw e.getCause() instanceof Exception ? (Exception) e.getCause() : e; }
        finally { pool.shutdownNow(); for (Process p : running) p.destroyForcibly(); }
    }

    /** Every .cpp of the folder, then one library. */
    void compile(File src) throws Exception {
        long t = System.nanoTime();
        said.line("making: the tools");
        unpack(); tmp.mkdirs();
        double tools = seconds(t);
        File obj = new File(made, "obj"); obj.mkdirs();
        File[] list = src.listFiles((d, n) -> n.endsWith(".cpp"));
        if (list == null || list.length == 0) throw new IOException("nothing to build in " + src);
        Arrays.sort(list, Comparator.comparingLong(File::length).reversed());              // the long ones first: no waiting at the end
        List<String> flags = new ArrayList<>(Arrays.asList(new String(Files.readAllBytes(new File(kit, "flags.txt").toPath())).trim().replace("@KIT@", kit.getPath()).split("\\s+")));
        flags.add("-I" + src);
        ExecutorService pool = Executors.newFixedThreadPool(jobs);
        AtomicInteger done = new AtomicInteger(); AtomicLong sum = new AtomicLong();
        List<Future<?>> all = new ArrayList<>();
        try {
            for (File f : list) all.add(pool.submit(() -> {
                File o = new File(obj, f.getName().replace(".cpp", ".o"));
                if (!o.exists()) { begin(); try {
                    long one = System.nanoTime();
                    File part = new File(obj, o.getName() + ".part");
                    List<String> a = new ArrayList<>(flags); Collections.addAll(a, "-c", f.getPath(), "-o", part.getPath());
                    run("libkit_clang.so", a);
                    if (!part.renameTo(o)) throw new IOException("cannot keep " + o);
                    sum.addAndGet(System.nanoTime() - one);
                } finally { end(); } }
                said.line("making: " + done.incrementAndGet() + " of " + list.length + " after " + Math.round(seconds(t)) + " s");
                return null;
            }));
            for (Future<?> f : all) f.get();
        } catch (ExecutionException e) {
            throw e.getCause() instanceof Exception ? (Exception) e.getCause() : e;
        } finally { pool.shutdownNow(); for (Process p : running) p.destroyForcibly(); }
        double compiled = seconds(t);
        List<String> a = new ArrayList<>(Arrays.asList("-flavor", "gnu", "-shared", "-m", "aarch64linux", "-Bsymbolic", "--gc-sections", "--eh-frame-hdr", "--hash-style=gnu", "-z", "relro", "-z", "max-page-size=16384", "-z", "now", "--strip-all",
            "--no-undefined", "-soname", "libgame.so", "-o", new File(made, "libgame.part").getPath()));
        for (File f : list) a.add(new File(obj, f.getName().replace(".cpp", ".o")).getPath());
        a.add(programs + "/libmain.so"); a.add(kit + "/libc.so");
        File args = new File(tmp, "link.txt");
        Files.write(args.toPath(), String.join("\n", a.subList(2, a.size())).getBytes());
        run("libkit_lld.so", Arrays.asList("-flavor", "gnu", "@" + args));
        if (!new File(made, "libgame.part").renameTo(result(c))) throw new IOException("cannot keep the game part");
        clear(obj);
        said.line(String.format(Locale.ROOT, "made: %.0f s with %d at a time" + (gentle ? ", gently" : "") + " (tools %.0f s, linking %.0f s), all pieces added up %.0f s, %d MB", seconds(t), jobs, tools, seconds(t) - compiled, sum.get() / 1e9, result(c).length() >> 20));
    }
    private static double seconds(long from) { return (System.nanoTime() - from) / 1e9; }
}

package com.clipquicksend.app;

import android.content.ContentProvider;
import android.content.ContentValues;
import android.content.Context;
import android.content.res.AssetFileDescriptor;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.os.ParcelFileDescriptor;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileNotFoundException;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.util.concurrent.atomic.AtomicInteger;

/**
 * Plain-Java test-only ContentProvider compiled solely into androidTest APK so it runs cleanly in the
 * instrumentation process (com.clipquicksend.app.debug.test) without requiring Kotlin stdlib, while
 * simulating real cross-process mutable/revoked URI behavior over Binder IPC.
 */
public final class TestMutableImageProvider extends ContentProvider {
    public static final String AUTHORITY = "com.clipquicksend.app.debug.testmutable";
    public static final Uri CONTENT_URI = Uri.parse("content://" + AUTHORITY + "/image.png");

    private volatile boolean denyAccess = false;
    private volatile boolean forceDeclaredLengthMismatch = false;
    private volatile boolean forceUnknownLength = false;
    private volatile boolean forceUnknownLengthOverLimit = false;
    private volatile boolean stallPipeForever = false;
    private volatile long slowGetTypeMs = 0L;
    private volatile long slowOpenMs = 0L;
    private final AtomicInteger openCallCount = new AtomicInteger(0);
    private volatile String lastOpenedThread = "";

    private File providerFile() {
        Context ctx = getContext();
        if (ctx == null) {
            throw new IllegalStateException("ContentProvider context unavailable");
        }
        return new File(ctx.getCacheDir(), "mutable_snap.png");
    }

    @Override
    public boolean onCreate() {
        return true;
    }

    @Override
    public Bundle call(String method, String arg, Bundle extras) {
        if ("writeBytes".equals(method)) {
            byte[] bytes = extras != null ? extras.getByteArray("bytes") : null;
            if (bytes == null) {
                bytes = new byte[0];
            }
            File f = providerFile();
            File parent = f.getParentFile();
            if (parent != null && !parent.exists()) {
                parent.mkdirs();
            }
            // Unlink prior inode before recreating file so pre-existing open FDs keep prior bytes intact.
            if (f.exists()) {
                //noinspection ResultOfMethodCallIgnored
                f.delete();
            }
            try (FileOutputStream fos = new FileOutputStream(f)) {
                fos.write(bytes);
                fos.getFD().sync();
            } catch (IOException e) {
                throw new RuntimeException("Failed writing mutable test file", e);
            }
            denyAccess = extras != null && extras.getBoolean("deny", false);
            forceDeclaredLengthMismatch = extras != null && extras.getBoolean("truncate", false);
            forceUnknownLength = extras != null && extras.getBoolean("unknownLength", false);
            forceUnknownLengthOverLimit = extras != null && extras.getBoolean("unknownOverLimit", false);
            stallPipeForever = extras != null && extras.getBoolean("stallPipe", false);
            slowGetTypeMs = extras != null ? extras.getLong("slowGetTypeMs", 0L) : 0L;
            slowOpenMs = extras != null ? extras.getLong("slowOpenMs", 0L) : 0L;
        } else if ("pwriteSameLen".equals(method)) {
            byte[] bytes = extras != null ? extras.getByteArray("bytes") : null;
            if (bytes == null) {
                throw new IllegalArgumentException("pwriteSameLen requires bytes");
            }
            File f = providerFile();
            if (!f.exists() || f.length() != bytes.length) {
                throw new IllegalStateException("File size mismatch for in-place same-length pwrite: file=" + f.length() + " new=" + bytes.length);
            }
            try (RandomAccessFile raf = new RandomAccessFile(f, "rw")) {
                raf.seek(0L);
                raf.write(bytes);
                raf.getFD().sync();
            } catch (IOException e) {
                throw new RuntimeException("pwriteSameLen failed", e);
            }
        } else if ("setFlags".equals(method)) {
            if (extras != null) {
                if (extras.containsKey("deny")) {
                    denyAccess = extras.getBoolean("deny", false);
                }
                if (extras.containsKey("truncate")) {
                    forceDeclaredLengthMismatch = extras.getBoolean("truncate", false);
                }
                if (extras.containsKey("unknownLength")) {
                    forceUnknownLength = extras.getBoolean("unknownLength", false);
                }
                if (extras.containsKey("unknownOverLimit")) {
                    forceUnknownLengthOverLimit = extras.getBoolean("unknownOverLimit", false);
                }
                if (extras.containsKey("stallPipe")) {
                    stallPipeForever = extras.getBoolean("stallPipe", false);
                }
                if (extras.containsKey("slowGetTypeMs")) {
                    slowGetTypeMs = extras.getLong("slowGetTypeMs", 0L);
                }
                if (extras.containsKey("slowOpenMs")) {
                    slowOpenMs = extras.getLong("slowOpenMs", 0L);
                }
            }
        } else if ("stats".equals(method)) {
            Bundle stats = new Bundle();
            stats.putInt("openCallCount", openCallCount.get());
            stats.putString("lastOpenedThread", lastOpenedThread);
            return stats;
        } else if ("cleanup".equals(method)) {
            denyAccess = false;
            forceDeclaredLengthMismatch = false;
            forceUnknownLength = false;
            forceUnknownLengthOverLimit = false;
            stallPipeForever = false;
            slowGetTypeMs = 0L;
            slowOpenMs = 0L;
            openCallCount.set(0);
            lastOpenedThread = "";
            File f = providerFile();
            if (f.exists()) {
                //noinspection ResultOfMethodCallIgnored
                f.delete();
            }
        }
        Bundle res = new Bundle();
        res.putBoolean("ok", true);
        return res;
    }

    @Override
    public String getType(Uri uri) {
        long delay = slowGetTypeMs;
        if (delay > 0L) {
            try {
                Thread.sleep(delay);
            } catch (InterruptedException ignored) {
            }
        }
        return denyAccess ? null : "image/png";
    }

    @Override
    public AssetFileDescriptor openAssetFile(Uri uri, String mode) throws FileNotFoundException {
        openCallCount.incrementAndGet();
        lastOpenedThread = Thread.currentThread().getName();
        long delay = slowOpenMs;
        if (delay > 0L) {
            try {
                Thread.sleep(delay);
            } catch (InterruptedException ignored) {
            }
        }
        if (denyAccess) {
            throw new SecurityException("Simulated URI grant revoked");
        }
        if (forceUnknownLengthOverLimit) {
            try {
                final ParcelFileDescriptor[] pipe = ParcelFileDescriptor.createPipe();
                Thread writer = new Thread(() -> {
                    try (ParcelFileDescriptor.AutoCloseOutputStream out =
                             new ParcelFileDescriptor.AutoCloseOutputStream(pipe[1])) {
                        byte[] chunk = new byte[128 * 1024];
                        long written = 0L;
                        long limit = 51L * 1024L * 1024L;
                        while (written < limit) {
                            out.write(chunk);
                            written += chunk.length;
                        }
                    } catch (IOException ignored) {
                    }
                });
                writer.setDaemon(true);
                writer.start();
                return new AssetFileDescriptor(pipe[0], 0L, AssetFileDescriptor.UNKNOWN_LENGTH);
            } catch (IOException e) {
                throw new FileNotFoundException("Failed creating oversized pipe: " + e.getMessage());
            }
        }
        if (stallPipeForever) {
            try {
                final ParcelFileDescriptor[] pipe = ParcelFileDescriptor.createPipe();
                Thread writer = new Thread(() -> {
                    try (ParcelFileDescriptor.AutoCloseOutputStream out =
                             new ParcelFileDescriptor.AutoCloseOutputStream(pipe[1])) {
                        byte[] pngHdr = new byte[]{(byte) 0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
                        out.write(pngHdr);
                        out.flush();
                        Thread.sleep(30_000L);
                    } catch (IOException | InterruptedException ignored) {
                    }
                });
                writer.setDaemon(true);
                writer.start();
                return new AssetFileDescriptor(pipe[0], 0L, AssetFileDescriptor.UNKNOWN_LENGTH);
            } catch (IOException e) {
                throw new FileNotFoundException("Failed creating stalled pipe: " + e.getMessage());
            }
        }
        File f = providerFile();
        if (!f.exists()) {
            throw new FileNotFoundException("No backing file");
        }
        if (forceDeclaredLengthMismatch || forceUnknownLength) {
            final byte[] bytes;
            try (FileInputStream fis = new FileInputStream(f);
                 ByteArrayOutputStream baos = new ByteArrayOutputStream()) {
                byte[] buf = new byte[4096];
                int r;
                while ((r = fis.read(buf)) > 0) {
                    baos.write(buf, 0, r);
                }
                bytes = baos.toByteArray();
            } catch (IOException e) {
                throw new FileNotFoundException("Failed reading backing file: " + e.getMessage());
            }
            final long realLen = bytes.length;
            final boolean isUnknownLen = forceUnknownLength;
            final boolean isTruncate = forceDeclaredLengthMismatch;
            try {
                final ParcelFileDescriptor[] pipe = ParcelFileDescriptor.createPipe();
                Thread writer = new Thread(() -> {
                    try (ParcelFileDescriptor.AutoCloseOutputStream out =
                             new ParcelFileDescriptor.AutoCloseOutputStream(pipe[1])) {
                        int nWrite = isTruncate ? Math.max(1, bytes.length / 2) : bytes.length;
                        out.write(bytes, 0, nWrite);
                    } catch (IOException ignored) {
                    }
                });
                writer.setDaemon(true);
                writer.start();
                return new AssetFileDescriptor(pipe[0], 0L, isUnknownLen ? AssetFileDescriptor.UNKNOWN_LENGTH : realLen);
            } catch (IOException e) {
                throw new FileNotFoundException("Failed creating pipe: " + e.getMessage());
            }
        }
        ParcelFileDescriptor pfd = ParcelFileDescriptor.open(f, ParcelFileDescriptor.MODE_READ_ONLY);
        return new AssetFileDescriptor(pfd, 0L, f.length());
    }

    @Override
    public Cursor query(Uri uri, String[] projection, String selection, String[] selectionArgs, String sortOrder) {
        return null;
    }

    @Override
    public Uri insert(Uri uri, ContentValues values) {
        return null;
    }

    @Override
    public int delete(Uri uri, String selection, String[] selectionArgs) {
        return 0;
    }

    @Override
    public int update(Uri uri, ContentValues values, String selection, String[] selectionArgs) {
        return 0;
    }
}

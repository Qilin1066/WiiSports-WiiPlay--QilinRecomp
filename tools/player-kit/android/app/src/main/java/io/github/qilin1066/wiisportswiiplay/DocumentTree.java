package io.github.qilin1066.wiisportswiiplay;

import android.content.ContentResolver;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.os.SystemClock;
import android.provider.DocumentsContract;
import android.provider.DocumentsContract.Document;

import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.InterruptedIOException;
import java.io.OutputStream;
import java.nio.file.Files;
import java.nio.file.StandardOpenOption;
import java.util.Collections;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import java.util.Set;
import java.util.function.LongConsumer;

final class DocumentTree {
    static final class Entry {
        final String id, name;
        final boolean folder;
        final long size;  // as the provider says, or -1 when it doesn't

        Entry(String id, String name, boolean folder, long size) {
            this.id = id;
            this.name = name;
            this.folder = folder;
            this.size = size;
        }
    }

    private static final long LISTING = 60_000;  // how long a folder may take to be listed, in milliseconds

    private DocumentTree() {}

    static List<Entry> children(ContentResolver resolver, Uri tree, String parent, boolean ignoreHidden) throws IOException {
        Uri children = DocumentsContract.buildChildDocumentsUriUsingTree(tree, parent);
        String[] columns = { Document.COLUMN_DOCUMENT_ID, Document.COLUMN_DISPLAY_NAME, Document.COLUMN_MIME_TYPE, Document.COLUMN_SIZE };
        // A folder kept online may be given in part, with a mark that the rest is still being fetched: taken as it was,
        // the disc was copied without those files.
        for (long end = SystemClock.elapsedRealtime() + LISTING;;) {
            try (Cursor cursor = resolver.query(children, columns, null, null, null)) {
                if (cursor == null) throw new IOException("Cannot read the chosen folder.");
                Bundle about = cursor.getExtras();
                String error = about == null ? null : about.getString(DocumentsContract.EXTRA_ERROR);
                if (error != null) throw new IOException("The chosen folder can't be read whole: " + error);
                if (about == null || !about.getBoolean(DocumentsContract.EXTRA_LOADING)) return entries(cursor, ignoreHidden);
            }
            if (SystemClock.elapsedRealtime() > end)
                throw new IOException("The app this folder is in is still fetching its list of files. Check your connection, or copy the folder to this device first, then try again.");
            try {
                Thread.sleep(500);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
                throw new InterruptedIOException("Cancelled");
            }
        }
    }

    // By the columns' names: some apps give their own columns in their own order, whatever is asked for.
    private static List<Entry> entries(Cursor cursor, boolean ignoreHidden) throws IOException {
        List<Entry> entries = new ArrayList<>();
        Set<String> names = new HashSet<>();
        int idAt = cursor.getColumnIndex(Document.COLUMN_DOCUMENT_ID), nameAt = cursor.getColumnIndex(Document.COLUMN_DISPLAY_NAME),
            mimeAt = cursor.getColumnIndex(Document.COLUMN_MIME_TYPE), sizeAt = cursor.getColumnIndex(Document.COLUMN_SIZE);
        if (idAt < 0 || nameAt < 0 || mimeAt < 0) throw new IOException("The app this folder is in doesn't list its files. Copy the folder to this device first, then choose it there.");
        while (cursor.moveToNext()) {
            String id = cursor.getString(idAt), name = cursor.getString(nameAt), mime = cursor.getString(mimeAt);
            if (ignoreHidden && name != null && name.startsWith(".") && !name.equals(".") && !name.equals("..")) continue;
            // A file whose type the provider doesn't say (some USB drive and network share providers leave
            // it empty) is a file: the whole copy was refused as "an invalid entry" for it.
            if (mime == null || mime.isEmpty()) mime = "application/octet-stream";
            if (id == null || id.isEmpty() || name == null || name.isEmpty() ||
                name.equals(".") || name.equals("..") || name.contains("/") || name.contains("\\"))
                throw new IOException("The chosen folder contains an invalid file or directory entry.");
            // (This device's storage doesn't tell capitals apart: "Art" and "art" would be one folder.)
            if (!names.add(name.toLowerCase(java.util.Locale.ROOT)))
                throw new IOException("The chosen folder contains two entries named " + name + " (in capitals or not), which this device can't keep apart.");
            long size = sizeAt < 0 || cursor.isNull(sizeAt) ? -1 : cursor.getLong(sizeAt);
            entries.add(new Entry(id, name, Document.MIME_TYPE_DIR.equals(mime), size));
        }
        return entries;
    }

    static long copy(ContentResolver resolver, Uri tree, String parent, File target, long copied, boolean ignoreHidden,
                     long interval, LongConsumer progress) throws IOException {
        return copy(resolver, tree, parent, target, copied, ignoreHidden, interval, progress, Collections.emptySet());
    }

    // The same, leaving out the folders whose document ids are in `skip` (copied later, on their own).
    static long copy(ContentResolver resolver, Uri tree, String parent, File target, long copied, boolean ignoreHidden,
                     long interval, LongConsumer progress, Set<String> skip) throws IOException {
        return copy(resolver, tree, parent, target, copied, ignoreHidden, interval, progress, new HashSet<>(), new byte[1024 * 1024], skip);
    }

    // The bytes of every file under a folder (its documents' sizes; one whose size the provider doesn't
    // tell counts 0), and a loop refused as copy refuses it.
    static long size(ContentResolver resolver, Uri tree, String parent) throws IOException {
        return size(resolver, tree, parent, new HashSet<>());
    }

    private static long size(ContentResolver resolver, Uri tree, String parent, Set<String> ancestors) throws IOException {
        if (!ancestors.add(parent)) throw new IOException("The chosen folder contains a directory loop.");
        long total = 0;
        try {
            for (Entry entry : children(resolver, tree, parent, true))
                total += entry.folder ? size(resolver, tree, entry.id, ancestors) : Math.max(0, entry.size);
        } finally {
            ancestors.remove(parent);
        }
        return total;
    }

    // The child folder named `name` (as the disc has it: exactly), or null.
    static Entry folder(ContentResolver resolver, Uri tree, String parent, String name) throws IOException {
        for (Entry entry : children(resolver, tree, parent, true))
            if (entry.folder && entry.name.equals(name)) return entry;
        return null;
    }

    private static long copy(ContentResolver resolver, Uri tree, String parent, File target, long copied, boolean ignoreHidden,
                             long interval, LongConsumer progress, Set<String> ancestors, byte[] buffer, Set<String> skip) throws IOException {
        if (!ancestors.add(parent)) throw new IOException("The chosen folder contains a directory loop.");
        try {
            Files.createDirectory(target.toPath());
            for (Entry entry : children(resolver, tree, parent, ignoreHidden)) {
                File output = new File(target, entry.name);
                if (entry.folder && skip.contains(entry.id)) continue;
                if (entry.folder) {
                    copied = copy(resolver, tree, entry.id, output, copied, ignoreHidden, interval, progress, ancestors, buffer, skip);
                    continue;
                }
                Uri document = DocumentsContract.buildDocumentUriUsingTree(tree, entry.id);
                long start = copied;
                try (InputStream input = resolver.openInputStream(document)) {
                    if (input == null) throw new IOException("Cannot open " + entry.name + ".");
                    try (OutputStream stream = Files.newOutputStream(output.toPath(), StandardOpenOption.CREATE_NEW, StandardOpenOption.WRITE)) {
                        for (int size; (size = input.read(buffer)) != -1;) {
                            // Cancel (BuildService) stops a copy of gigabytes here, not after it.
                            if (Thread.currentThread().isInterrupted()) throw new java.io.InterruptedIOException("Cancelled");
                            stream.write(buffer, 0, size);
                            long before = copied / interval;
                            copied += size;
                            if (copied / interval != before) progress.accept(copied);
                        }
                    }
                }
                // A folder kept online can end a file's stream early (the download dropped): the copy was kept
                // short. (A size of 0 with bytes behind it is a provider that doesn't know it.)
                if (entry.size > 0 && copied - start != entry.size)
                    throw new IOException(entry.name + " came through cut short (" + (copied - start) + " of " + entry.size
                        + " bytes). Check it is fully downloaded to this device, then try again.");
            }
            return copied;
        } finally {
            ancestors.remove(parent);
        }
    }
}

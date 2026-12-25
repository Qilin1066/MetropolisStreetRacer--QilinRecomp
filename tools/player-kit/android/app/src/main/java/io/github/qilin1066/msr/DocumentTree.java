package io.github.qilin1066.msr;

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
import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import java.util.Set;
import java.util.function.LongConsumer;

final class DocumentTree {
    static final class Entry {
        final String id, name;
        final boolean folder;
        final long size;  // in bytes; -1 when the provider doesn't say

        Entry(String id, String name, boolean folder, long size) {
            this.id = id;
            this.name = name;
            this.folder = folder;
            this.size = size;
        }
    }

    private static final long LISTING = 60000;  // ms to wait for a folder's whole list

    private DocumentTree() {}

    static List<Entry> children(ContentResolver resolver, Uri tree, String parent, boolean ignoreHidden) throws IOException {
        return children(resolver, tree, parent, ignoreHidden, false);
    }

    // lenient: an entry that couldn't be copied by its name (none, or one with a slash, which a
    // cloud drive allows) is passed over, and two entries of one name (a cloud drive allows that
    // too) are both listed, for the caller to refuse only if it needs that name. Otherwise either
    // refuses the whole folder, as a copy of all of it must.
    static List<Entry> children(ContentResolver resolver, Uri tree, String parent, boolean ignoreHidden, boolean lenient)
            throws IOException {
        List<Entry> entries = new ArrayList<>();
        Set<String> names = new HashSet<>();
        Uri children = DocumentsContract.buildChildDocumentsUriUsingTree(tree, parent);
        String[] columns = { Document.COLUMN_DOCUMENT_ID, Document.COLUMN_DISPLAY_NAME, Document.COLUMN_MIME_TYPE, Document.COLUMN_SIZE };
        // A folder kept online may be given in part, with a mark that the rest is still being fetched: taken as it
        // was, a disc's tracks were missed.
        for (long end = SystemClock.elapsedRealtime() + LISTING;;) {
            try (Cursor cursor = resolver.query(children, columns, null, null, null)) {
                if (cursor == null) throw new IOException("Cannot read the chosen folder.");
                Bundle about = cursor.getExtras();
                String error = about == null ? null : about.getString(DocumentsContract.EXTRA_ERROR);
                if (error != null) throw new IOException("The chosen folder can't be read whole: " + error);
                if (about == null || !about.getBoolean(DocumentsContract.EXTRA_LOADING)) {
                    read(cursor, entries, names, ignoreHidden, lenient);
                    return entries;
                }
            }
            if (SystemClock.elapsedRealtime() > end)
                throw new IOException("The app this folder is in is still fetching its list of files. Check your connection, "
                    + "or copy the folder to this device first, then try again.");
            try {
                Thread.sleep(500);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
                throw new InterruptedIOException("Stopped.");
            }
        }
    }

    // By the columns' names: some apps give their own columns in their own order, whatever is asked for.
    private static void read(Cursor cursor, List<Entry> entries, Set<String> names, boolean ignoreHidden, boolean lenient) throws IOException {
        int idAt = cursor.getColumnIndex(Document.COLUMN_DOCUMENT_ID), nameAt = cursor.getColumnIndex(Document.COLUMN_DISPLAY_NAME),
            mimeAt = cursor.getColumnIndex(Document.COLUMN_MIME_TYPE), sizeAt = cursor.getColumnIndex(Document.COLUMN_SIZE);
        if (idAt < 0 || nameAt < 0 || mimeAt < 0)
            throw new IOException("The app this folder is in doesn't list its files. Copy the folder to this device first, then choose it there.");
        while (cursor.moveToNext()) {
            String id = cursor.getString(idAt), name = cursor.getString(nameAt), mime = cursor.getString(mimeAt);
            long size = sizeAt < 0 || cursor.isNull(sizeAt) ? -1 : cursor.getLong(sizeAt);
            if (ignoreHidden && name != null && name.startsWith(".") && !name.equals(".") && !name.equals("..")) continue;
            if (id == null || id.isEmpty() || mime == null || mime.isEmpty() || name == null || name.isEmpty() ||
                name.equals(".") || name.equals("..") || name.contains("/") || name.contains("\\")) {
                if (lenient) continue;
                throw new IOException("The chosen folder contains an invalid file or directory entry.");
            }
            if (!names.add(name) && !lenient) throw new IOException("The chosen folder contains duplicate entries named " + name + ".");
            entries.add(new Entry(id, name, Document.MIME_TYPE_DIR.equals(mime), size));
        }
    }

    static long copy(ContentResolver resolver, Uri tree, String parent, File target, long copied, boolean ignoreHidden,
                     long interval, LongConsumer progress) throws IOException {
        return copy(resolver, tree, parent, target, copied, ignoreHidden, interval, progress, new HashSet<>(), new byte[1024 * 1024]);
    }

    private static long copy(ContentResolver resolver, Uri tree, String parent, File target, long copied, boolean ignoreHidden,
                             long interval, LongConsumer progress, Set<String> ancestors, byte[] buffer) throws IOException {
        if (!ancestors.add(parent)) throw new IOException("The chosen folder contains a directory loop.");
        try {
            Files.createDirectory(target.toPath());
            for (Entry entry : children(resolver, tree, parent, ignoreHidden)) {
                File output = new File(target, entry.name);
                if (entry.folder) {
                    copied = copy(resolver, tree, entry.id, output, copied, ignoreHidden, interval, progress, ancestors, buffer);
                    continue;
                }
                Uri document = DocumentsContract.buildDocumentUriUsingTree(tree, entry.id);
                try (InputStream input = resolver.openInputStream(document)) {
                    if (input == null) throw new IOException("Cannot open " + entry.name + ".");
                    try (OutputStream stream = Files.newOutputStream(output.toPath(), StandardOpenOption.CREATE_NEW, StandardOpenOption.WRITE)) {
                        for (int size; (size = input.read(buffer)) != -1;) {
                            stream.write(buffer, 0, size);
                            long before = copied / interval;
                            copied += size;
                            if (copied / interval != before) progress.accept(copied);
                        }
                    }
                }
            }
            return copied;
        } finally {
            ancestors.remove(parent);
        }
    }
}

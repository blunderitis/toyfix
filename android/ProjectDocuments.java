package dev.mandala.toyfix;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.ContentResolver;
import android.content.SharedPreferences;
import android.content.UriPermission;
import java.nio.charset.StandardCharsets;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.provider.DocumentsContract;
import android.provider.DocumentsContract.Document;
import android.widget.EditText;
import android.widget.Toast;
import java.io.*;
import java.util.*;

final class ProjectDocuments {
    static final int OPEN = 9410, FOLDER = 9411, SAVE = 9412, VIDEO = 9413;
    private static final String[] INFO = {Document.COLUMN_DISPLAY_NAME, Document.COLUMN_DOCUMENT_ID,
                                          Document.COLUMN_MIME_TYPE};
    private final ToyFixActivity activity;
    private final ContentResolver resolver;
    private final File root;
    private final Map<String, Access> grants = new java.util.concurrent.ConcurrentHashMap<>();
    private final SharedPreferences locations;
    // Matches AndroidPicker in project_input.hpp.
    private static final int SCENE = 0, SCENE_OR_FBX = 1, PROJECT_FOLDER = 2, SAVE_PROJECT = 3, SHADER = 4,
                             IMAGE = 5, FBX = 6, EXPORT_VIDEO = 7, POSTPROCESS = 8, NOTES = 9, COLLECT = 10;
    private int selection;
    private String suggested;
    private static final class Access {
        final Uri tree, document;
        final String name;
        Access(Uri tree, Uri document, String name) {
            this.tree = tree;
            this.document = document;
            this.name = name;
        }
    }
    ProjectDocuments(ToyFixActivity a) {
        activity = a;
        resolver = a.getContentResolver();
        root = new File(a.getCacheDir(), "project-documents");
        locations = a.getSharedPreferences("project-locations", Activity.MODE_PRIVATE);
    }
    String rootPath() { return root.getAbsolutePath(); }

    void pick(final int mode, final String suggestion) {
        activity.runOnUiThread(new Runnable() {
            public void run() {
                selection = mode;
                suggested = suggestion;
                final int request = mode == EXPORT_VIDEO ? VIDEO : mode == SAVE_PROJECT ? SAVE : (mode == PROJECT_FOLDER || mode == COLLECT) ? FOLDER : OPEN;
                Intent i = new Intent(request == VIDEO ? Intent.ACTION_CREATE_DOCUMENT : request == OPEN ? Intent.ACTION_OPEN_DOCUMENT
                                                      : Intent.ACTION_OPEN_DOCUMENT_TREE);
                if (request == OPEN)
                    i.addCategory(Intent.CATEGORY_OPENABLE).setType("*/*");
                if (request == VIDEO)
                    i.addCategory(Intent.CATEGORY_OPENABLE).setType("video/mp4").putExtra(Intent.EXTRA_TITLE, suggestion);
                i.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_WRITE_URI_PERMISSION);
                try {
                    activity.startActivityForResult(i, request);
                } catch (RuntimeException e) {
                    fail(e);
                }
            }
        });
    }
    private void fail(Exception e) {
        Toast.makeText(activity, "ToyFix: " + e.getMessage(), Toast.LENGTH_LONG).show();
        ToyFixActivity.documentChosen(selection, null);
    }
    private static boolean safeName(String name) {
        return name != null && !name.isEmpty() && !name.equals(".") && !name.equals("..") &&
            name.indexOf('/') < 0 && name.indexOf('\\') < 0 && name.indexOf('\0') < 0;
    }
    private String displayName(Uri uri) throws IOException {
        try (Cursor c = resolver.query(uri, new String[] {Document.COLUMN_DISPLAY_NAME}, null, null, null)) {
            if (c != null && c.moveToFirst() && safeName(c.getString(0)))
                return c.getString(0);
        }
        throw new IOException("The provider did not supply a valid filename");
    }
    private void chosen(Uri tree, Uri doc, String name) throws IOException {
        if (!safeName(name))
            throw new IOException("Invalid project filename");
        Uri location = tree == null ? doc : tree;
        String id = UUID.nameUUIDFromBytes(location.toString().getBytes(StandardCharsets.UTF_8)).toString();
        File dir = new File(root, id);
        if (!dir.isDirectory() && !dir.mkdirs())
            throw new IOException("Cannot prepare the document session");
        grants.put(id, new Access(tree, doc, name));
        for (UriPermission p : resolver.getPersistedUriPermissions()) {
            if (location.equals(p.getUri())) {
                locations.edit()
                    .putString(id, location.toString())
                    .putString(id + ".name", name)
                    .putBoolean(id + ".tree", tree != null)
                    .apply();
                break;
            }
        }
        ToyFixActivity.documentChosen(selection, (selection == COLLECT ? dir : new File(dir, name)).getPath());
    }
    private Uri childList(Uri tree, String parent) {
        return DocumentsContract.buildChildDocumentsUriUsingTree(tree, parent);
    }
    private Uri treeDoc(Uri tree, String id) { return DocumentsContract.buildDocumentUriUsingTree(tree, id); }
    boolean result(final int request, int result, Intent data) {
        if (request < OPEN || request > VIDEO)
            return false;
        if (result != Activity.RESULT_OK || data == null || data.getData() == null) {
            ToyFixActivity.documentChosen(selection, null);
            return true;
        }
        final Uri uri = data.getData();
        try {
            int flags = data.getFlags() &
                        (Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_WRITE_URI_PERMISSION);
            if (request != VIDEO && (data.getFlags() & Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION) != 0) {
                try {
                    resolver.takePersistableUriPermission(uri, flags);
                } catch (SecurityException ignored) {
                    // The current selection still holds a temporary grant.
                }
            }
            if (request == VIDEO) {
                chosen(null, uri, displayName(uri));
            } else if (request == OPEN) {
                String name = displayName(uri), lower = name.toLowerCase(Locale.ROOT);
                boolean accepted;
                switch (selection) {
                case FBX:
                    accepted = lower.endsWith(".fbx");
                    break;
                case NOTES:
                    accepted = lower.endsWith(".txt") || lower.endsWith(".md");
                    break;
                case POSTPROCESS:
                case SHADER:
                    accepted = lower.endsWith(".shader");
                    break;
                case IMAGE:
                    accepted = lower.matches(".*\\.(png|jpe?g|ppm)");
                    break;
                default:
                    accepted =
                        lower.endsWith(".toyfix") || (selection == SCENE_OR_FBX && lower.endsWith(".fbx"));
                }
                if (!accepted)
                    throw new IOException("Unexpected file type: " + name);
                chosen(null, uri, name);
            } else if (selection == COLLECT) {
                chosen(uri, null, "ToyFix");
            } else if (request == FOLDER) {
                List<String> names = new ArrayList<>();
                try (Cursor c = resolver.query(childList(uri, DocumentsContract.getTreeDocumentId(uri)), INFO,
                                               null, null, null)) {
                    if (c == null)
                        throw new IOException("Cannot list this project folder");
                    while (c.moveToNext()) {
                        String n = c.getString(0);
                        if (safeName(n) && n.toLowerCase(Locale.ROOT).endsWith(".toyfix") &&
                            !Document.MIME_TYPE_DIR.equals(c.getString(2)))
                            names.add(n);
                    }
                }
                if (names.isEmpty())
                    throw new IOException("No .toyfix scene in this folder");
                if (names.size() == 1)
                    chosen(uri, null, names.get(0));
                else {
                    Collections.sort(names, String.CASE_INSENSITIVE_ORDER);
                    final String[] list = names.toArray(new String[0]);
                    new AlertDialog.Builder(activity)
                        .setTitle("Open scene")
                        .setOnCancelListener(d -> ToyFixActivity.documentChosen(selection, null))
                        .setItems(list,
                                  (dialog, which) -> {
                                      try {
                                          chosen(uri, null, list[which]);
                                      } catch (IOException e) {
                                          fail(e);
                                      }
                                  })
                        .show();
                }
            } else {
                EditText input = new EditText(activity);
                input.setSingleLine(true);
                input.setText(suggested);
                input.selectAll();
                new AlertDialog.Builder(activity)
                    .setTitle("Save project as")
                    .setView(input)
                    .setNegativeButton("Cancel", (d, w) -> ToyFixActivity.documentChosen(SAVE_PROJECT, null))
                    .setOnCancelListener(d -> ToyFixActivity.documentChosen(SAVE_PROJECT, null))
                    .setPositiveButton(
                        "Save",
                        (d, w) -> {
                            String n = input.getText().toString().trim();
                            if (!n.toLowerCase(Locale.ROOT).endsWith(".toyfix"))
                                n += ".toyfix";
                            try {
                                if (!safeName(n) || n.equals(".toyfix"))
                                    throw new IOException("Enter a project filename");
                                final String name = n;
                                if (resolveChild(uri, DocumentsContract.getTreeDocumentId(uri), name) !=
                                    null) {
                                    new AlertDialog.Builder(activity)
                                        .setMessage("Replace " + name + "?")
                                        .setPositiveButton("Replace", (a, b) -> finishSave(uri, name))
                                        .setNegativeButton(
                                            "Cancel",
                                            (a, b) -> ToyFixActivity.documentChosen(SAVE_PROJECT, null))
                                        .setOnCancelListener(
                                            a -> ToyFixActivity.documentChosen(SAVE_PROJECT, null))
                                        .show();
                                } else
                                    finishSave(uri, name);
                            } catch (Exception e) {
                                fail(e);
                            }
                        })
                    .show();
            }
        } catch (Exception e) {
            fail(e);
        }
        return true;
    }
    private void finishSave(Uri tree, String name) {
        try {
            chosen(tree, null, name);
        } catch (Exception e) {
            fail(e);
        }
    }
    private Uri resolveChild(Uri tree, String parent, String name) throws IOException {
        try (Cursor c = resolver.query(childList(tree, parent), INFO, null, null, null)) {
            if (c == null)
                throw new IOException("Cannot read project folder");
            while (c.moveToNext())
                if (name.equals(c.getString(0)))
                    return treeDoc(tree, c.getString(1));
        }
        return null;
    }
    private Uri resolve(String path, boolean create) throws IOException {
        String prefix = root.getPath() + "/";
        if (!path.startsWith(prefix))
            throw new IOException("Unknown document session");
        String[] parts = path.substring(prefix.length()).split("/");
        if (parts.length < 2)
            throw new IOException("Missing document name");
        Access access = grants.get(parts[0]);
        if (access == null) {
            String saved = locations.getString(parts[0], null);
            if (saved == null)
                throw new IOException("Reopen the project in the Android picker");
            Uri uri = Uri.parse(saved);
            boolean folder = locations.getBoolean(parts[0] + ".tree", false);
            access = new Access(folder ? uri : null, folder ? null : uri,
                                locations.getString(parts[0] + ".name", ""));
            grants.put(parts[0], access);
        }
        if (access.tree == null) {
            if (parts.length == 2 && parts[1].equals(access.name))
                return access.document;
            if (create)
                throw new IOException("Use Save As and select a project folder for sidecars");
            return null;
        }
        Uri doc = treeDoc(access.tree, DocumentsContract.getTreeDocumentId(access.tree));
        for (int i = 1; i < parts.length; i++) {
            if (!safeName(parts[i]))
                throw new IOException("Invalid document name");
            Uri next = resolveChild(access.tree, DocumentsContract.getDocumentId(doc), parts[i]);
            if (next == null && create) {
                next = DocumentsContract.createDocument(
                    resolver, doc,
                    i + 1 == parts.length ? "application/octet-stream" : Document.MIME_TYPE_DIR, parts[i]);
                if (next == null)
                    throw new IOException("Cannot create " + parts[i]);
                if (!parts[i].equals(displayName(next))) {
                    DocumentsContract.deleteDocument(resolver, next);
                    throw new IOException("The provider changed the requested filename");
                }
            }
            if (next == null)
                return null;
            doc = next;
        }
        return doc;
    }
    public long modified(String path) throws IOException {
        Uri uri = resolve(path, false);
        if (uri != null)
            try (Cursor c =
                     resolver.query(uri, new String[] {Document.COLUMN_LAST_MODIFIED}, null, null, null)) {
                if (c != null && c.moveToFirst())
                    return c.getLong(0);
            }
        return -1;
    }
    public boolean exists(String path) throws IOException { return resolve(path, false) != null; }
    public int openRead(String path) throws IOException {
        Uri uri = resolve(path, false);
        if (uri == null)
            return -1;
        ParcelFileDescriptor p = resolver.openFileDescriptor(uri, "r");
        if (p == null)
            throw new IOException("Cannot open " + uri);
        return p.detachFd();
    }
    public void put(String path, String source) throws IOException {
        Uri uri = resolve(path, true);
        try (InputStream in = new FileInputStream(source);
             OutputStream out = resolver.openOutputStream(uri, "wt")) {
            if (out == null)
                throw new IOException("Cannot write " + path);
            byte[] buf = new byte[32768];
            int n;
            while ((n = in.read(buf)) != -1)
                out.write(buf, 0, n);
        }
    }
    public void remove(String path) throws IOException {
        Uri uri = resolve(path, false);
        if (uri != null && !DocumentsContract.deleteDocument(resolver, uri))
            throw new IOException("Cannot remove " + path);
    }
}

package org.gowaport.android;

import android.content.Context;
import android.net.Uri;
import android.os.ParcelFileDescriptor;

import java.io.FileNotFoundException;

/**
 * The disc as the player's own .iso, chosen once with the system file picker
 * (no extraction, no extra space). The runtime reads it through ps3kit's ISO
 * VFS (ps3kit/vfs/iso_vfs.c), from a descriptor this process opens.
 *
 * The launch environment carries the image as PS3_VFS_ISO_URI=<content uri>;
 * resolveEnv, in the process that runs the title, opens it and hands the
 * runtime PS3_VFS_ISO_FD=<fd> instead.
 */
final class DiscImage {
    static final String ENV_URI = "PS3_VFS_ISO_URI=";
    static final String MOUNT = "/ps3iso";

    private DiscImage() {}

    static String[] resolveEnv(Context ctx, String[] env, StringBuilder note) {
        if (env == null) return null;
        String[] out = env.clone();
        for (int i = 0; i < out.length; i++) {
            if (!out[i].startsWith(ENV_URI)) continue;
            Uri uri = Uri.parse(out[i].substring(ENV_URI.length()));
            try {
                ParcelFileDescriptor pfd = ctx.getContentResolver().openFileDescriptor(uri, "r");
                if (pfd == null) throw new FileNotFoundException("no descriptor");
                out[i] = "PS3_VFS_ISO_FD=" + pfd.detachFd();   // owned by the runtime from here
                note.append("[gowa] disc image: ").append(uri).append('\n');
            } catch (Exception e) {
                out[i] = "PS3_VFS_ISO_FD=-1";
                note.append("[gowa] cannot open the disc image ").append(uri).append(": ")
                    .append(e).append(" -- choose it again in the app\n");
            }
        }
        return out;
    }
}

package io.github.qilin1066.ghoulies;

import java.io.IOException;
import java.io.InputStream;
import java.util.List;

// Where the game is copied from: a folder of the device's (DocumentTree) or a disc image (XboxDisc).
interface DiscSource {
    final class Entry {
        final String path;   // from the disc's top, with '/'; a folder comes before what it holds
        final long size;     // -1 when the source doesn't say
        final boolean folder;
        final Object place;  // the source's own: where to read it

        Entry(String path, long size, boolean folder, Object place) {
            this.path = path;
            this.size = size;
            this.folder = folder;
            this.place = place;
        }
    }

    List<Entry> entries() throws IOException;

    InputStream open(Entry file) throws IOException;
}

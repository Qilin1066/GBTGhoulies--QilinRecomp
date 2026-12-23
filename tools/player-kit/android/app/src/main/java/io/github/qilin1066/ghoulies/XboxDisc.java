package io.github.qilin1066.ghoulies;

import java.io.EOFException;
import java.io.IOException;
import java.io.InputStream;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Set;

// The files of an Xbox disc image (XDVDFS), as recomp/src/xiso.cpp reads them: read here from the
// document the player chose, which the recompiler's process can't open. Nothing of Android's is
// used, so tools/tests/android_check.py runs it on a computer.
final class XboxDisc implements DiscSource {
    // The image isn't an Xbox disc's, or is damaged.
    static final class BadImage extends IOException {
        final boolean notADisc;

        BadImage(String message, boolean notADisc) {
            super(message);
            this.notADisc = notADisc;
        }
    }

    private static final int SECTOR = 2048, VOLUME_SECTOR = 32, FOLDER = 0x10, MAX_DEPTH = 64, MAX_ENTRIES = 1 << 20;
    private static final byte[] MAGIC = "MICROSOFT*XBOX*MEDIA".getBytes(StandardCharsets.US_ASCII);
    // Where the game's partition starts: an image of it alone, then whole-disc images.
    private static final long[] PARTITIONS = { 0, 0x18300000L, 0x0FD90000L, 0x02080000L };

    private final FileChannel image;
    private final long size;

    XboxDisc(FileChannel image) throws IOException {
        this.image = image;
        size = image.size();
    }

    private ByteBuffer read(long at, int length) throws IOException {
        ByteBuffer data = ByteBuffer.allocate(length).order(ByteOrder.LITTLE_ENDIAN);
        while (data.hasRemaining())
            if (image.read(data, at + data.position()) < 0) throw new EOFException("the image ends early");
        data.flip();
        return data;
    }

    private static boolean magicAt(ByteBuffer data, int at) {
        for (int i = 0; i < MAGIC.length; ++i) if (data.get(at + i) != MAGIC[i]) return false;
        return true;
    }

    private static final class Table {
        final long at;
        final int size, depth;
        final String prefix;

        Table(long at, int size, String prefix, int depth) {
            this.at = at;
            this.size = size;
            this.prefix = prefix;
            this.depth = depth;
        }
    }

    @Override public List<Entry> entries() throws IOException {
        for (long partition : PARTITIONS) {
            long at = partition + (long) VOLUME_SECTOR * SECTOR;
            if (at + SECTOR > size) continue;
            ByteBuffer volume = read(at, SECTOR);
            if (!magicAt(volume, 0) || !magicAt(volume, SECTOR - MAGIC.length)) continue;
            return walk(partition, volume.getInt(20) & 0xFFFFFFFFL, volume.getInt(24));
        }
        throw new BadImage("not an Xbox disc image", true);
    }

    private List<Entry> walk(long partition, long rootSector, int rootSize) throws IOException {
        List<Entry> found = new ArrayList<>();
        ArrayDeque<Table> tables = new ArrayDeque<>();
        Set<Long> seenTables = new HashSet<>();
        if (rootSize != 0) tables.add(new Table(partition + rootSector * SECTOR, rootSize, "", 0));
        while (!tables.isEmpty()) {
            Table table = tables.remove();
            if (table.size < 0 || table.size > 64 << 20 || table.at + table.size > size)
                throw new BadImage("a folder is outside the image: " + table.prefix, false);
            if (table.depth > MAX_DEPTH || !seenTables.add(table.at))
                throw new BadImage("its folders go round in a loop: " + table.prefix, false);
            ByteBuffer data = read(table.at, table.size);
            if (table.size >= 2 && (data.getShort(0) & 0xFFFF) == 0xFFFF) continue;  // an empty folder
            // A binary tree of entries, each naming its left and right ones by their place in the table.
            ArrayDeque<Integer> places = new ArrayDeque<>();
            Set<Integer> seen = new HashSet<>();
            Set<String> names = new HashSet<>();
            places.add(0);
            while (!places.isEmpty()) {
                int place = places.remove();
                if (!seen.add(place) || found.size() > MAX_ENTRIES)
                    throw new BadImage("a folder's entries go round in a loop: " + table.prefix, false);
                if (place + 14 > table.size) throw new BadImage("an entry is outside its folder: " + table.prefix, false);
                int length = data.get(place + 13) & 0xFF;
                if (length == 0 || place + 14 + length > table.size)
                    throw new BadImage("an entry has no proper name: " + table.prefix, false);
                byte[] raw = new byte[length];
                for (int i = 0; i < length; ++i) raw[i] = data.get(place + 14 + i);
                String name = new String(raw, StandardCharsets.ISO_8859_1);
                if (!plain(name)) throw new BadImage("a file name isn't one: " + table.prefix + name, false);
                if (!names.add(name.toLowerCase(Locale.ROOT)))
                    throw new BadImage("two files have one name: " + table.prefix + name, false);
                long at = partition + (data.getInt(place + 4) & 0xFFFFFFFFL) * SECTOR;
                long bytes = data.getInt(place + 8) & 0xFFFFFFFFL;
                boolean folder = (data.get(place + 12) & FOLDER) != 0;
                String path = table.prefix + name;
                if (bytes != 0 && at + bytes > size) throw new BadImage("the image is cut short: " + path, false);
                found.add(new Entry(path, folder ? 0 : bytes, folder, at));
                if (folder && bytes != 0)
                    tables.add(new Table(at, (int) Math.min(bytes, Integer.MAX_VALUE), path + "/", table.depth + 1));
                for (int side = 0; side < 4; side += 2) {
                    int next = data.getShort(place + side) & 0xFFFF;
                    if (next != 0 && next != 0xFFFF) places.add(next * 4);
                }
            }
        }
        return found;
    }

    private static boolean plain(String name) {
        if (name.equals(".") || name.equals("..")) return false;
        for (int i = 0; i < name.length(); ++i)
            if (name.charAt(i) < 32 || "/\\:*?\"<>|".indexOf(name.charAt(i)) >= 0) return false;
        return true;
    }

    @Override public InputStream open(Entry file) {
        long start = (Long) file.place, end = start + file.size;
        return new InputStream() {
            private long at = start;

            @Override public int read() throws IOException {
                byte[] one = new byte[1];
                return read(one, 0, 1) < 0 ? -1 : one[0] & 0xFF;
            }

            @Override public int read(byte[] into, int offset, int length) throws IOException {
                if (length == 0) return 0;
                if (at >= end) return -1;
                int got = image.read(ByteBuffer.wrap(into, offset, (int) Math.min(length, end - at)), at);
                if (got < 0) throw new EOFException("the image ends early");
                at += got;
                return got;
            }
        };
    }
}

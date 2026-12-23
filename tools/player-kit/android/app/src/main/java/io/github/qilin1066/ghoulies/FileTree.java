package io.github.qilin1066.ghoulies;

import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.stream.Collectors;
import java.util.stream.Stream;

// An extracted disc in a folder the app reads by itself: its own copy, being moved to another
// storage, or one the player put in the app's folder.
final class FileTree implements DiscSource {
    private final Path top;

    FileTree(File top) { this.top = top.toPath(); }

    @Override public List<Entry> entries() throws IOException {
        List<Path> all;
        try (Stream<Path> files = Files.walk(top)) {  // (a folder before what it holds)
            all = files.filter(file -> !file.equals(top)).collect(Collectors.toList());
        }
        List<Entry> entries = new ArrayList<>();
        for (Path file : all) {
            boolean folder = Files.isDirectory(file);
            entries.add(new Entry(top.relativize(file).toString(), folder ? 0 : Files.size(file), folder, file));
        }
        return entries;
    }

    @Override public InputStream open(Entry file) throws IOException { return Files.newInputStream((Path) file.place); }
}

// Reads a jar written by eco::jvm::JarWriter with java.util.jar.JarInputStream, which checks
// every STORED entry's size and CRC-32 against its local header, and prints one line per entry
// ("name size crc-in-hex") after the manifest's Main-Class. Used by jvm-classfile-test.

import java.io.FileInputStream;
import java.io.IOException;
import java.util.jar.JarEntry;
import java.util.jar.JarInputStream;
import java.util.jar.Manifest;

public final class ZipCheck {
    public static void main(String[] args) throws IOException {
        try (JarInputStream in = new JarInputStream(new FileInputStream(args[0]), true)) {
            Manifest m = in.getManifest();
            System.out.println("Main-Class: " + (m == null ? "<no manifest>" : m.getMainAttributes().getValue("Main-Class")));
            JarEntry e;
            byte[] buf = new byte[8192];
            while ((e = in.getNextJarEntry()) != null) {
                long n = 0;
                int r;
                while ((r = in.read(buf)) > 0) {
                    n += r;
                }
                System.out.println(e.getName() + " " + n + " " + Long.toHexString(e.getCrc()));
            }
        }
    }
}

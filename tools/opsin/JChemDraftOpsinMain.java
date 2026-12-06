// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: MIT
//
// Minimal, zero-JNA command-line wrapper around open-source OPSIN 2.9.0 (`opsin-core`, MIT License)
// compiled Ahead-of-Time (AOT) via GraalVM Community Edition (`GPL-2.0-only WITH Classpath-exception-2.0`)
// into the standalone zero-JVM helper executable `jchemdraft-opsin`.

import java.io.BufferedReader;
import java.io.BufferedWriter;
import java.io.InputStreamReader;
import java.io.OutputStreamWriter;
import java.nio.charset.StandardCharsets;
import uk.ac.cam.ch.wwmm.opsin.NameToStructure;
import uk.ac.cam.ch.wwmm.opsin.NameToStructureConfig;
import uk.ac.cam.ch.wwmm.opsin.OpsinResult;

public final class JChemDraftOpsinMain {
    // Pre-initialized at GraalVM Native Image build time so all XML lexicons and finite-state
    // automata reside in the read-only image heap with near-zero cold-process startup latency.
    private static final NameToStructure NTS;

    static {
        NTS = NameToStructure.getInstance();
        NTS.parseChemicalName("(2R)-butan-2-ol");
        NTS.parseChemicalName("(1R,4S)-bicyclo[2.2.1]hept-2-ene");
        NTS.parseChemicalName("spiro[4.5]decan-2-one");
        NTS.parseChemicalName("1H-indole-3-carboxylic acid");
    }

    private enum OutputFormat {
        SMILES,
        EXTENDED_SMILES,
        CML
    }

    private static String extractResult(OpsinResult res, OutputFormat fmt) {
        if (res == null || res.getStatus() != OpsinResult.OPSIN_RESULT_STATUS.SUCCESS) {
            return null;
        }
        switch (fmt) {
            case SMILES:
                return res.getSmiles();
            case EXTENDED_SMILES:
                return res.getExtendedSmiles();
            case CML:
                return res.getCml();
            default:
                return null;
        }
    }

    public static void main(String[] args) throws Exception {
        OutputFormat fmt = OutputFormat.SMILES;
        NameToStructureConfig cfg = new NameToStructureConfig();
        boolean verboseErr = false;
        boolean batchTabMode = false;
        String directName = null;

        for (int i = 0; i < args.length; ++i) {
            String arg = args[i];
            if ("-osmi".equals(arg) || "--output=smi".equals(arg)) {
                fmt = OutputFormat.SMILES;
            } else if ("-oextsmi".equals(arg) || "--output=extsmi".equals(arg)) {
                fmt = OutputFormat.EXTENDED_SMILES;
            } else if ("-ocml".equals(arg) || "--output=cml".equals(arg)) {
                fmt = OutputFormat.CML;
            } else if ("-r".equals(arg) || "--allowRadicals".equals(arg)) {
                cfg.setAllowRadicals(true);
            } else if ("-w".equals(arg) || "--wildcardRadicals".equals(arg)) {
                cfg.setAllowRadicals(true);
                cfg.setOutputRadicalsAsWildCardAtoms(true);
            } else if ("-a".equals(arg) || "--allowAcidsWithoutAcid".equals(arg)) {
                cfg.setInterpretAcidsWithoutTheWordAcid(true);
            } else if ("-s".equals(arg) || "--allowUninterpretableStereo".equals(arg)) {
                cfg.setWarnRatherThanFailOnUninterpretableStereochemistry(true);
            } else if ("--batch".equals(arg)) {
                batchTabMode = true;
            } else if ("--name".equals(arg) && i + 1 < args.length) {
                directName = args[++i];
            } else if ("-v".equals(arg) || "--verbose".equals(arg)) {
                verboseErr = true;
                cfg.setDetailedFailureAnalysis(true);
            } else if ("--version".equals(arg) || "-V".equals(arg)) {
                System.out.println("jchemdraft-opsin 0.8.0 (OPSIN " + NameToStructure.getVersion() + ", MIT; GraalVM CE AOT)");
                return;
            } else if ("-h".equals(arg) || "--help".equals(arg)) {
                System.out.println("Usage: jchemdraft-opsin [-osmi|-oextsmi|-ocml] [-r] [-w] [-a] [-s] [-v] [--name <iupac>] < names.txt");
                return;
            }
        }

        if (directName != null) {
            String trimmed = directName.trim();
            if (trimmed.isEmpty()) {
                System.err.println("Chemical name is empty.");
                System.exit(1);
            }
            cfg.setDetailedFailureAnalysis(true);
            OpsinResult res = NTS.parseChemicalName(trimmed, cfg);
            String rendered = extractResult(res, fmt);
            if (rendered != null && !rendered.isEmpty()) {
                System.out.println(rendered.replace("\r", "").replace("\n", ""));
                return;
            }
            String msg = (res != null) ? res.getMessage() : null;
            System.err.println((msg != null && !msg.isEmpty()) ? msg : "OPSIN could not interpret chemical name.");
            System.exit(1);
        }

        try (BufferedReader in = new BufferedReader(new InputStreamReader(System.in, StandardCharsets.UTF_8));
             BufferedWriter out = new BufferedWriter(new OutputStreamWriter(System.out, StandardCharsets.UTF_8))) {
            String line;
            while ((line = in.readLine()) != null) {
                String trimmed = line.trim();
                if (trimmed.isEmpty()) {
                    if (batchTabMode) {
                        out.write("ERR\tEmpty input\n");
                    } else {
                        out.write('\n');
                    }
                    out.flush();
                    continue;
                }
                OpsinResult res = NTS.parseChemicalName(trimmed, cfg);
                String rendered = extractResult(res, fmt);
                if (rendered != null && !rendered.isEmpty()) {
                    String clean = rendered.replace("\r", "").replace("\n", "");
                    if (batchTabMode) {
                        out.write("OK\t" + clean + "\n");
                    } else {
                        out.write(clean + "\n");
                    }
                } else {
                    String msg = (res != null && res.getMessage() != null && !res.getMessage().isEmpty())
                        ? res.getMessage().replace('\r', ' ').replace('\n', ' ').replace('\t', ' ')
                        : "OPSIN could not interpret chemical name.";
                    if (batchTabMode) {
                        out.write("ERR\t" + msg + "\n");
                    } else {
                        if (verboseErr) {
                            System.err.println(msg);
                        }
                        out.write('\n');
                    }
                }
                out.flush();
            }
        }
    }
}

package runtime;

import eco.runtime.JsNumber;
import eco.runtime.Rt;
import runtime.support.T;

/**
 * Float to text: JavaScript's Number.prototype.toString (JsNumber; RuntimeExports.cpp print_float,
 * StringOps.hpp formatFloatShortest). The first table is test/allocator/StringOpsTest.cpp's plus the
 * E2E expectations of R2 §8; the second is doubles whose expected text was printed by node 22's
 * String(x) (bit patterns in hex).
 */
public final class JsNumberTest {
    private JsNumberTest() {}

    public static void main(String[] args) {
        T t = T.start("JsNumberTest");
        Object[][] known = {
            {0.0, "0"},
            {-0.0, "0"},
            {1e9, "1000000000"},
            {-1e9, "-1000000000"},
            {1e20, "100000000000000000000"},
            {1e21, "1e+21"},
            {1.5e300, "1.5e+300"},
            {1e300, "1e+300"},
            {0.000001, "0.000001"},
            {-0.000001, "-0.000001"},
            {0.0000015, "0.0000015"},
            {1e-7, "1e-7"},
            {-1e-7, "-1e-7"},
            {1.5e-7, "1.5e-7"},
            {1.25e-7, "1.25e-7"},
            {0.1, "0.1"},
            {3.14, "3.14"},
            {2.5, "2.5"},
            {1.0, "1"},
            {-1.0, "-1"},
            {100.0, "100"},
            {123456789.125, "123456789.125"},
            {5e-324, "5e-324"},
            {1.7976931348623157e308, "1.7976931348623157e+308"},
            {9007199254740993.0, "9007199254740992"},
            {2.718281828459045, "2.718281828459045"},
            {0.7853981633974483, "0.7853981633974483"},
            {0.1 + 0.2, "0.30000000000000004"},
            {1.0 / 3.0, "0.3333333333333333"},
            {123e-20, "1.23e-18"},
            {2e23, "2e+23"},
            {Double.NaN, "NaN"},
            {Double.POSITIVE_INFINITY, "Infinity"},
            {Double.NEGATIVE_INFINITY, "-Infinity"},
        };
        for (Object[] k : known) {
            double d = (Double) k[0];
            t.eq("JsNumber.toString(" + d + ")", k[1], JsNumber.toString(d));
        }
        String[][] fromNode = {
            {"1019b2662de5bea7", "4.137934327403598e-231"},
            {"1189568f6fa61fb", "2.2405283381157143e-303"},
            {"124212dd4de70913", "1e-220"},
            {"12d1a66c1e139edd", "5e-218"},
            {"1316100725988694", "1e-216"},
            {"134d761", "1e-316"},
            {"13eaee90b964b047", "1e-212"},
            {"1a253eda614071a4", "1e-182"},
            {"1a90991a9bfa58c8", "1e-180"},
            {"1e4fd98632ed382d", "1.1061595023860807e-162"},
            {"222f37ad21436d0c", "5e-144"},
            {"2279204642f7f7f4", "1.287794795866299e-142"},
            {"23e7424348ca1c9c", "1e-135"},
            {"2f52f8ac174d6123", "1e-80"},
            {"30fdaccafc1e24dd", "1.0497149447150116e-72"},
            {"34eea6608e29b24d", "1e-53"},
            {"34feef63f97d79c", "1e-292"},
            {"39b4484bfeebc2a0", "1e-30"},
            {"3abe7853d12c9d9b", "9.845397347302903e-26"},
            {"3adeb3073ebe0b", "1.4946888728671144e-307"},
            {"3ca2ff7a9c977b05", "1.3182486113718863e-16"},
            {"3ee4fd38fe1560ec", "0.000010008407061932023"},
            {"3ee6f7961d0a2c9e", "0.00001095158305133007"},
            {"3ee8dcf388336093", "0.00001185564565846256"},
            {"3eebc04947c1817b", "0.000013232764324467381"},
            {"3efb8aeab7b881ea", "0.000026266712195634473"},
            {"3eff797ecc239fc3", "0.000030016509079993996"},
            {"3f0722112b48be20", "0.000044122837980938934"},
            {"3f08fe53fca1b9ae", "0.00004767125899795013"},
            {"3f64a27fad76014a", "0.0025188916876574307"},
            {"40531ec8d0790881", "76.48100673503542"},
            {"4078f00000000000", "399"},
            {"407c6e8f5c28f5c3", "454.91"},
            {"4096d40000000000", "1461"},
            {"40b7f52492492492", "6133.142857142857"},
            {"40bb5ddb6db6db6e", "7005.857142857143"},
            {"416233da0cac46b8", "9543376.396029815"},
            {"4325e18435339a17", "3079466227715339.5"},
            {"4335f7847c805005", "6183122907451397"},
            {"4372d46e2d5cd3b0", "84801908053457660"},
            {"439e19251e0a23aa", "542201376626240100"},
            {"43aa8545e6a921a9", "955505236935496800"},
            {"43da46e7d36218d3", "7573822353703128000"},
            {"441ce5ca704444a5", "133266751120590060000"},
            {"44406a7f76eb5a6d", "605643776445243900000"},
            {"482d6329f1c35ca5", "5e+39"},
            {"49d5e531a0a1c873", "5e+47"},
            {"4c9f3140c673dfbe", "1.2531061410120605e+61"},
            {"4e7cad23de82d7b", "5e-285"},
            {"511a5b01b605557b", "5e+82"},
            {"52341b8ebe2ef1c7", "1e+88"},
            {"6c9290ba9a38c7d1", "1e+215"},
            {"6e614a52dffc6799", "5e+223"},
            {"749b4781ead1989e", "5e+253"},
            {"753aa3d4df50af0b", "5e+256"},
            {"7e48ff18ead460", "2.695467153015964e-306"},
            {"7ed754e31cd072da", "1e+303"},
            {"8085d4861dfcc582", "-3.88589950830183e-306"},
            {"80b95d3b19585444", "-3.6119795584477587e-305"},
            {"80e9df19d882a2bd", "-2.9473777616410336e-304"},
            {"8134184a33a4fc8b", "-7.325711914882e-303"},
            {"832201cecf6f783c", "-1.4097337408644395e-293"},
            {"84af8e595d0a0be1", "-4.144735134479094e-286"},
            {"854f2a2fbebf0e92", "-4.1915852946628374e-283"},
            {"8e098784afc68dcd", "-4.785789053881183e-241"},
            {"94eb8d7c23e0c11a", "-6.704660349533701e-208"},
            {"a606b3df6f51dce1", "-1.6769030381595092e-125"},
            {"aeb4ec12bb843007", "-1.0769802779452735e-83"},
            {"b893cb31986c9cec", "-3.722786004098981e-36"},
            {"baf384b10b8f53bd", "-1.0090738291177772e-24"},
            {"bed1200dc51b5488", "-0.00000408296826189426"},
            {"c1069cd", "1e-315"},
            {"c4000312b3186719", "-36921167678554710000"},
            {"d18e3b9b374169", "1e-304"},
            {"d2d564552b4dbfd8", "-1.0894029992192816e+91"},
            {"e6c53f0530ed65c0", "-1.1555481253008004e+187"},
            {"e944cbb02d4c7225", "-1.2435973754417055e+199"},
            {"f8fe073e08ac809a", "-6.497804923348144e+274"},
        };
        for (String[] k : fromNode) {
            double d = Double.longBitsToDouble(Long.parseUnsignedLong(k[0], 16));
            t.eq("JsNumber.toString(0x" + k[0] + ")", k[1], JsNumber.toString(d));
        }
        // Every one of these parses back to the same double.
        java.util.Random r = new java.util.Random(42);
        int bad = 0;
        for (int n = 0; n < 200_000; n++) {
            double d = Double.longBitsToDouble(r.nextLong());
            if (Double.isNaN(d) || Double.isInfinite(d)) {
                continue;
            }
            String s = JsNumber.toString(d);
            if (Double.parseDouble(s) != d) {
                bad++;
            }
        }
        t.eq("round trips of 200000 random doubles that fail", 0, bad);

        t.eq("String.fromFloat", "1e+21", Rt.stringFromFloat(1e21));
        t.eq("String.fromInt", "-9223372036854775808", Rt.stringFromInt(Long.MIN_VALUE));
        t.done();
    }
}

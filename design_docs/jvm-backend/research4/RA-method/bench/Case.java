/** One benchmark configuration: run(iter) performs callsPerRun() closure applications. */
public interface Case {
    long run(int iter);
    long callsPerRun();
}

public class Hello {
  public static void main(String[] args) {
    System.out.println("Hello from " + System.getProperty("java.vm.name") + " " + System.getProperty("java.vm.version")
        + ", " + System.getProperty("os.arch") + ", " + args.length + " args");
  }
}

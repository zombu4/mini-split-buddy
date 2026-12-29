// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Renders the cases check_templates.py wrote with Jinjava and compares each output with Python Jinja's.
// Run by check_templates.py when JINJAVA_CP is set (jinjava with its dependencies, jackson-databind among them).
import com.fasterxml.jackson.databind.ObjectMapper;
import com.hubspot.jinjava.Jinjava;
import com.hubspot.jinjava.interpret.RenderResult;
import java.io.File;
import java.util.List;
import java.util.Map;

public class JinjavaCheck {
  @SuppressWarnings("unchecked")
  public static void main(String[] args) throws Exception {
    List<Map<String, Object>> cases = new ObjectMapper().readValue(new File(args[0]), List.class);
    Jinjava jinjava = new Jinjava();
    int failures = 0;
    for (Map<String, Object> c : cases) {
      String template = (String) c.get("template");
      RenderResult r = jinjava.renderForResult(template, (Map<String, Object>) c.get("vars"));
      String want = (String) c.get("python");
      String got = r.getOutput();
      // Jinja prints Python's names for booleans and nothing-values, Jinjava Java's.
      if (!r.getErrors().isEmpty() || !same(got, want)) {
        System.out.println("FAIL (Jinjava): " + c.get("topic") + ": " + template + " " + c.get("vars") + " gave '"
            + got + "', Python '" + want + "' " + r.getErrors());
        failures++;
      }
    }
    System.out.println("templates (Jinjava): " + cases.size() + " renders, " + failures + " failures");
    System.exit(failures == 0 ? 0 : 1);
  }

  private static boolean same(String a, String b) {
    return a.equals(b) || a.equalsIgnoreCase(b) || (a.isEmpty() && b.equals("None"));
  }
}

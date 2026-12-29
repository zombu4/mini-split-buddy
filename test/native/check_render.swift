// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// The WebKit half of check_render.js: each case of the stub file is loaded from a directory of page files, with the
// stub dongle's answers, in a WKWebView and written as a PNG picture of the whole page. The pages are served under a
// scheme of their own (WKURLSchemeHandler, https://developer.apple.com/documentation/webkit/wkurlschemehandler).
// Use: check_render <stub file> <page directory> <picture directory>
import AppKit
import WebKit

struct Case: Decodable { let name: String, url: String, file: String, width: Int, theme: String, filled: String }
struct Stub: Decodable { let `init`: String, cases: [Case], api: [String: String] }

let args = CommandLine.arguments
let stub = try! JSONDecoder().decode(Stub.self, from: Data(contentsOf: URL(fileURLWithPath: args[1])))
let pages = URL(fileURLWithPath: args[2]), pictures = URL(fileURLWithPath: args[3])

func fail(_ what: String) -> Never {
  print("FAIL: webkit " + what)
  exit(1)
}

final class Dongle: NSObject, WKURLSchemeHandler {
  let page: String, file: String
  init(page: String, file: String) {
    self.page = page
    self.file = file
  }
  func webView(_ w: WKWebView, start task: WKURLSchemeTask) {
    let url = task.request.url!
    let types = ["html": "text/html; charset=utf-8", "css": "text/css; charset=utf-8",
                 "js": "text/javascript; charset=utf-8"]
    var status = 200, type = "application/json", body = Data()
    if let answer = stub.api[url.path] {
      body = Data(answer.utf8)
    } else {
      let asked = pages.appendingPathComponent(url.path == page ? file : url.lastPathComponent)
      if let data = try? Data(contentsOf: asked) {
        body = data
        type = types[asked.pathExtension] ?? type
      } else {
        status = 404
      }
    }
    task.didReceive(HTTPURLResponse(url: url, statusCode: status, httpVersion: "HTTP/1.1",
                                    headerFields: ["Content-Type": type, "Cache-Control": "no-store"])!)
    task.didReceive(body)
    task.didFinish()
  }
  func webView(_ w: WKWebView, stop task: WKURLSchemeTask) {}
}

final class Shooter: NSObject, WKNavigationDelegate {
  var index = 0
  var web: WKWebView!

  func next() {
    if index >= stub.cases.count { exit(0) }
    let c = stub.cases[index]
    let configuration = WKWebViewConfiguration()
    configuration.websiteDataStore = .nonPersistent()
    configuration.setURLSchemeHandler(Dongle(page: c.url, file: c.file), forURLScheme: "dongle")
    configuration.userContentController.addUserScript(
      WKUserScript(source: stub.`init`, injectionTime: .atDocumentStart, forMainFrameOnly: true))
    web = WKWebView(frame: NSRect(x: 0, y: 0, width: c.width, height: 900), configuration: configuration)
    web.appearance = NSAppearance(named: c.theme == "dark" ? .darkAqua : .aqua)
    web.navigationDelegate = self
    web.load(URLRequest(url: URL(string: "dongle://test" + c.url)!))
  }

  func webView(_ w: WKWebView, didFinish n: WKNavigation!) {
    let c = stub.cases[index]
    DispatchQueue.main.asyncAfter(deadline: .now() + 0.8) {
      let script = "document.querySelector('\(c.filled)') ? document.documentElement.scrollHeight : 0"
      w.evaluateJavaScript(script) { result, _ in
        guard let height = result as? Int, height > 0 else { fail(c.name + ": the page was not filled") }
        w.frame = NSRect(x: 0, y: 0, width: c.width, height: height)
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) {
          w.takeSnapshot(with: nil) { image, _ in
            guard let tiff = image?.tiffRepresentation, let bitmap = NSBitmapImageRep(data: tiff),
                  let png = bitmap.representation(using: .png, properties: [:]) else { fail(c.name + ": no picture") }
            try! png.write(to: pictures.appendingPathComponent(c.name + ".png"))
            self.index += 1
            self.next()
          }
        }
      }
    }
  }
}

let app = NSApplication.shared
app.setActivationPolicy(.prohibited)
let shooter = Shooter()
DispatchQueue.main.async { shooter.next() }
DispatchQueue.main.asyncAfter(deadline: .now() + 180) { fail("timed out") }
app.run()

// A small XML reader for preset files: elements, attributes, text and the predefined and numeric
// entities. No DTDs (a DOCTYPE is rejected, so no entity expansion) and no namespaces beyond the
// prefix kept in the name. DOMParser is not available in a Web Worker, hence this.

export interface XmlElement {
  name: string; // with its prefix: "crs:ToneCurvePV2012"
  attrs: Record<string, string>;
  children: XmlElement[];
  text: string; // the element's own text, entities decoded, trimmed
}

export class XmlError extends Error {}

// Deeper documents are rejected: presets nest a few levels, and walk() recurses per level.
const DEPTH_MAX = 64;

const ENTITIES: Record<string, string> = { amp: "&", lt: "<", gt: ">", quot: '"', apos: "'" };

function decode(s: string): string {
  return s.replace(/&(#x[0-9a-fA-F]+|#\d+|[a-z]+);/g, (m, e: string) => {
    if (e[0] !== "#") {
      if (!(e in ENTITIES)) throw new XmlError(`unknown entity ${m}`);
      return ENTITIES[e];
    }
    const code = e[1] === "x" ? parseInt(e.slice(2), 16) : parseInt(e.slice(1), 10);
    if (code > 0x10ffff) throw new XmlError(`bad character reference ${m}`);
    return String.fromCodePoint(code);
  });
}

const NAME = "[A-Za-z_][\\w.:-]*";
const ATTR_RE = new RegExp(`(${NAME})\\s*=\\s*("([^"]*)"|'([^']*)')`, "g");
const TAG_RE = new RegExp(`<(/?)(${NAME})((?:\\s+${NAME}\\s*=\\s*(?:"[^"]*"|'[^']*'))*)\\s*(/?)>`, "y");

// The document's root element.
export function parseXml(text: string): XmlElement {
  const root: XmlElement = { name: "", attrs: {}, children: [], text: "" };
  const stack = [root];
  let i = 0;
  while (i < text.length) {
    const lt = text.indexOf("<", i);
    const top = stack[stack.length - 1];
    if (lt < 0) {
      if (text.slice(i).trim()) throw new XmlError("text after the root element");
      break;
    }
    if (lt > i) top.text += decode(text.slice(i, lt));
    const rest = text.slice(lt, lt + 9);
    if (rest.startsWith("<!--")) {
      const end = text.indexOf("-->", lt + 4);
      if (end < 0) throw new XmlError("unclosed comment");
      i = end + 3;
      continue;
    }
    if (rest.startsWith("<?")) {
      const end = text.indexOf("?>", lt + 2);
      if (end < 0) throw new XmlError("unclosed processing instruction");
      i = end + 2;
      continue;
    }
    if (rest.startsWith("<![CDATA[")) {
      const end = text.indexOf("]]>", lt + 9);
      if (end < 0) throw new XmlError("unclosed CDATA section");
      top.text += text.slice(lt + 9, end);
      i = end + 3;
      continue;
    }
    if (rest.startsWith("<!")) throw new XmlError("DOCTYPE and other declarations are not accepted");
    TAG_RE.lastIndex = lt;
    const m = TAG_RE.exec(text);
    if (!m) throw new XmlError(`malformed tag at character ${lt}`);
    const [whole, close, name, attrText, selfClose] = m;
    i = lt + whole.length;
    if (close) {
      if (stack.length < 2 || top.name !== name) throw new XmlError(`</${name}> does not close <${top.name}>`);
      top.text = top.text.trim();
      stack.pop();
      continue;
    }
    const attrs: Record<string, string> = {};
    for (const a of attrText.matchAll(ATTR_RE)) attrs[a[1]] = decode(a[3] ?? a[4]);
    const el: XmlElement = { name, attrs, children: [], text: "" };
    top.children.push(el);
    if (selfClose) continue;
    if (stack.length > DEPTH_MAX) throw new XmlError(`elements nested deeper than ${DEPTH_MAX} levels`);
    stack.push(el);
  }
  if (stack.length > 1) throw new XmlError(`<${stack[stack.length - 1].name}> is not closed`);
  if (root.children.length !== 1) throw new XmlError("not one root element");
  return root.children[0];
}

// Every element of the tree, depth first.
export function* walk(el: XmlElement): Generator<XmlElement> {
  yield el;
  for (const c of el.children) yield* walk(c);
}

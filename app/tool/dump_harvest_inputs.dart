// Runs the app's photo preprocessing on a folder of labelled photos and saves
// the model inputs, so ml/ can check the phone gets the same accuracy:
//
//   dart run tool/dump_harvest_inputs.dart <dir with not_ready/ and ready/> <out.bin>
//
// Writes <out.bin> (float32, N x 224 x 224 x 3) and <out.bin>.names.txt.
import 'dart:io';
import 'dart:typed_data';

import 'package:mushroom_farm/ml/harvest_input.dart';

void main(List<String> args) {
  if (args.length != 2) {
    stderr.writeln('usage: dump_harvest_inputs.dart <photo dir> <out.bin>');
    exit(64);
  }
  final out = File(args[1]).openSync(mode: FileMode.write);
  final names = <String>[];
  for (final label in ['not_ready', 'ready']) {
    final files = Directory('${args[0]}/$label').listSync().whereType<File>().toList()
      ..sort((a, b) => a.path.compareTo(b.path));
    for (final f in files) {
      final x = harvestInput(f.readAsBytesSync());
      if (x == null) {
        stderr.writeln('unreadable: ${f.path}');
        continue;
      }
      out.writeFromSync(x.buffer.asUint8List(x.offsetInBytes, x.lengthInBytes));
      names.add('$label/${f.uri.pathSegments.last}');
    }
  }
  out.closeSync();
  File('${args[1]}.names.txt').writeAsStringSync('${names.join('\n')}\n');
  stdout.writeln('${names.length} photos -> ${args[1]} (${Float32List.bytesPerElement * 224 * 224 * 3 * names.length} bytes)');
}

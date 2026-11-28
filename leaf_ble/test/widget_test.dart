import 'package:flutter_test/flutter_test.dart';
import 'package:leaf_ble/main.dart';

void main() {
  testWidgets('LEAF brand renders', (tester) async {
    await tester.pumpWidget(const LeafBleApp());
    expect(find.text('LEAF'), findsOneWidget);
  });
}

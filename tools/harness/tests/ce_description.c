#include "harness.h"
#include <wchar.h>

#define MIN(a,b) ((a) < (b) ? (a) : (b))
#define MAX(a,b) ((a) > (b) ? (a) : (b))
enum { _ui_widget_type_container = 0 };
typedef struct { short y0, y1; } rectangle2d;
struct widget_instance
{
	struct widget_instance *child, *parent, *next;
	short vertical_offset, type;
	boolean visible;
	long definition_tag_index;
	union
	{
		struct { struct widget_instance *extended_description; } list;
		struct { short string_list_index; } text_box;
	} parameters;
};

static struct { rectangle2d bounds; } definition = {{0, 23}};
#define ui_widget_definition_get(index) (&definition)
#include "rows.inc"

int main(void)
{
	struct widget_instance list = {0}, row = {0}, help = {0};
	rectangle2d bounds = {361, 420};

	list.child = &row;
	list.parameters.list.extended_description = &help;
	row.visible = TRUE;
	row.parent = &list;
	row.vertical_offset = 234;
	ui_widget_port_rows[0].row = &row;
	ui_widget_port_rows[0].description = L"One\r\nTwo";
	help.parameters.text_box.string_list_index = ui_widget_port_row_description(&row);
	ui_widget_port_description_bounds(&help, &bounds, 0);
	CHECK(bounds.y0 == 361, "moved a short description");
	ui_widget_port_rows[0].description = L"One\r\nTwo\r\nThree";
	ui_widget_port_description_bounds(&help, &bounds, 0);
	CHECK(bounds.y0 == 312 && bounds.y1 == 420, "three lines need space above the buttons");
	bounds.y0 = 361;
	row.vertical_offset = 300;
	ui_widget_port_description_bounds(&help, &bounds, 4);
	CHECK(bounds.y0 == 335, "overlapped the bottom row on a displaced list");
	list.parameters.list.extended_description = NULL;
	bounds.y0 = 361;
	ui_widget_port_description_bounds(&help, &bounds, 0);
	CHECK(bounds.y0 == 361, "moved a different screen's text box");
	return 0;
}

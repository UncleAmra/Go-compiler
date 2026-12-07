// ERROR 8: x redeclared in this block
package main

import "fmt"

func main() {
	var x int
	var x int
	fmt.Println(x)
}
